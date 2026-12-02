#!/usr/bin/python3
"""Continue a systemd suspend request after charger maintenance wakeups."""

from contextlib import ExitStack
from dataclasses import dataclass
import errno
import json
import os
from pathlib import Path
import struct
import subprocess
import sys
import time


MAINTENANCE_ACTIONS = frozenset({
    "wdog-bark", "bat-temp", "batt-temp-delta", "temp-change",
    "usbin-icl-change", "chg-state-change", "temperature-change",
})
EXTERNAL_ACTIONS = frozenset({
    "pm8xxx_rtc_alarm", "dwc3", "dp_hs_phy_irq", "dm_hs_phy_irq", "ss_phy_irq",
})
INPUT_EVENT = struct.Struct("llHHi")
EV_KEY, EV_REL, EV_ABS, EV_SW = 1, 2, 3, 5
ABS_MT_TRACKING_ID = 0x39
USB_SLEEP_POLICY = "@usb_sleep_policy@"
BUSCTL = "@busctl@"
NEARD_SERVICE = "org.neard"
NEARD_ADAPTER_IFACE = "org.neard.Adapter"
MAX_MAINTENANCE_CYCLES = 10
MIN_MAINTENANCE_INTERVAL_S = 10.0
MAX_RAPID_MAINTENANCE = 3


@dataclass(frozen=True)
class Irq:
    count: int
    actions: frozenset[str]
    chip: str
    wakeup: bool


def read_irqs():
    lines = Path("/proc/interrupts").read_text().splitlines()
    cpu_count = len(lines[0].split())
    result = {}
    for line in lines[1:]:
        number, _, rest = line.partition(":")
        if not number.strip().isdecimal():
            continue
        number = int(number)
        path = Path("/sys/kernel/irq") / str(number)
        try:
            actions = frozenset(filter(None, path.joinpath("actions").read_text().strip().split(",")))
            chip = path.joinpath("chip_name").read_text().strip()
            wakeup = path.joinpath("wakeup").read_text().strip() == "enabled"
        except FileNotFoundError:
            # An IRQ removed during hot-unplug cannot authorize another sleep.
            continue
        result[number] = Irq(sum(map(int, rest.split()[:cpu_count])), actions, chip, wakeup)
    return result


def read_wakeup_irq():
    try:
        return int(Path("/sys/power/pm_wakeup_irq").read_text())
    except OSError as error:
        if error.errno == errno.ENODATA:
            return None
        raise


def maintenance_wakeup(before, after, wakeup_irq, summary_action):
    changed = {
        number: irq for number, irq in after.items()
        if number not in before or irq.count != before[number].count
    }
    children = [irq for irq in changed.values() if irq.chip == "qcom-i2c-pmic"]

    def maintenance(irq):
        if not irq.actions:
            return False
        if irq.actions <= MAINTENANCE_ACTIONS:
            return True
        # The GPIO summary wakes the system before nested IRQs are dispatched.
        return (summary_action is not None
                and irq.actions == {summary_action} and bool(children)
                and all(child.actions and child.actions <= MAINTENANCE_ACTIONS
                        for child in children))

    source = changed.get(wakeup_irq)
    if source is None or not maintenance(source):
        return False

    # pm_wakeup_irq records only the first IRQ; preserve concurrent RTC/USB wakes.
    for number, irq in changed.items():
        if irq.actions & EXTERNAL_ACTIONS:
            return False
        was_wakeup = number in before and before[number].wakeup
        if (irq.wakeup or was_wakeup) and not maintenance(irq):
            return False
    return True


def interactive_event(event_type, code, value):
    return ((event_type == EV_KEY and value > 0)
            or (event_type == EV_REL and value != 0)
            or event_type == EV_SW
            or (event_type == EV_ABS and code == ABS_MT_TRACKING_ID and value >= 0))


class InputMonitor:
    def __init__(self):
        self.stack = ExitStack()
        self.fds = []

    def __enter__(self):
        try:
            for path in sorted(Path("/dev/input").glob("event*")):
                fd = os.open(path, os.O_RDONLY | os.O_NONBLOCK | os.O_CLOEXEC)
                self.stack.callback(os.close, fd)
                self.fds.append(fd)
        except BaseException:
            self.stack.close()
            raise
        return self

    def __exit__(self, *args):
        self.stack.close()

    def active(self):
        active = False
        for fd in tuple(self.fds):
            while True:
                try:
                    data = os.read(fd, INPUT_EVENT.size * 64)
                except BlockingIOError:
                    break
                except OSError as error:
                    if error.errno != errno.ENODEV:
                        raise
                    data = b""
                if not data:
                    # AVRCP teardown during suspend is not user input.
                    # ExitStack still owns the descriptor until this monitor exits.
                    self.fds.remove(fd)
                    break
                for _, _, event_type, code, value in INPUT_EVENT.iter_unpack(data):
                    active |= interactive_event(event_type, code, value)
        return active


def apply_usb_sleep_policy(action):
    result = subprocess.run([USB_SLEEP_POLICY, action], check=False)
    if result.returncode != 0:
        print(f"USB sleep policy {action} exited with {result.returncode}", file=sys.stderr, flush=True)


def _dbus_variant_bool(props, key):
    entry = props.get(key)
    if isinstance(entry, dict):
        return bool(entry.get("data"))
    return bool(entry)


def prepare_nfc_sleep():
    """Power off any active neard adapters before s2idle to release PN547 VEN / LN_BB_CLK2."""
    saved = []
    try:
        result = subprocess.run(
            [BUSCTL, "--system", "--json=short", "call", NEARD_SERVICE, "/",
             "org.freedesktop.DBus.ObjectManager", "GetManagedObjects"],
            check=False, capture_output=True, text=True, timeout=5,
        )
        if result.returncode != 0:
            return saved
        payload = json.loads(result.stdout)
        objects = payload.get("data", [{}])[0]
        if not isinstance(objects, dict):
            return saved
    except (OSError, ValueError, subprocess.SubprocessError) as error:
        print(f"Skipping NFC pre-sleep check: {error}", file=sys.stderr, flush=True)
        return saved

    for path, interfaces in objects.items():
        if not isinstance(interfaces, dict):
            continue
        adapter = interfaces.get(NEARD_ADAPTER_IFACE)
        if not isinstance(adapter, dict) or not _dbus_variant_bool(adapter, "Powered"):
            continue
        polling = _dbus_variant_bool(adapter, "Polling")
        if polling:
            subprocess.run(
                [BUSCTL, "--system", "call", NEARD_SERVICE, path, NEARD_ADAPTER_IFACE, "StopPollLoop"],
                check=False, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=5,
            )
        off = subprocess.run(
            [BUSCTL, "--system", "set-property", NEARD_SERVICE, path,
             NEARD_ADAPTER_IFACE, "Powered", "b", "false"],
            check=False, capture_output=True, text=True, timeout=5,
        )
        if off.returncode == 0:
            saved.append((path, polling))
        else:
            print(f"Failed to power off NFC adapter {path} before sleep: {off.stderr.strip()}",
                  file=sys.stderr, flush=True)
    return saved


def restore_nfc_sleep(saved):
    for path, polling in saved:
        try:
            on = subprocess.run(
                [BUSCTL, "--system", "set-property", NEARD_SERVICE, path,
                 NEARD_ADAPTER_IFACE, "Powered", "b", "true"],
                check=False, capture_output=True, text=True, timeout=5,
            )
            if on.returncode != 0:
                print(f"Failed to restore NFC adapter {path} power: {on.stderr.strip()}",
                      file=sys.stderr, flush=True)
                continue
            if polling:
                subprocess.run(
                    [BUSCTL, "--system", "call", NEARD_SERVICE, path,
                     NEARD_ADAPTER_IFACE, "StartPollLoop", "s", "Initiator"],
                    check=False, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=5,
                )
        except (OSError, subprocess.SubprocessError) as error:
            print(f"Failed to restore NFC adapter {path}: {error}", file=sys.stderr, flush=True)


def read_summary_action():
    try:
        return Path("/sys/class/power_supply/parallel/device").resolve(strict=True).parent.name
    except OSError as error:
        print(
            f"Parallel charger summary device unavailable ({error}); continuing without GPIO summary matching",
            file=sys.stderr,
            flush=True,
        )
        return None


def main():
    summary_action = read_summary_action()
    nfc_saved = prepare_nfc_sleep()
    apply_usb_sleep_policy("prepare")
    try:
        with InputMonitor() as inputs:
            before = read_irqs()
            cycles = 0
            rapid_cycles = 0
            while True:
                started = time.monotonic()
                subprocess.run(["/usr/lib/systemd/systemd-sleep", "suspend"], check=True)
                elapsed = time.monotonic() - started
                wakeup_irq = read_wakeup_irq()
                after = read_irqs()
                if inputs.active() or not maintenance_wakeup(before, after, wakeup_irq, summary_action):
                    print(f"Suspend completed on wakeup IRQ {wakeup_irq}", flush=True)
                    return 0

                cycles += 1
                rapid_cycles = rapid_cycles + 1 if elapsed < MIN_MAINTENANCE_INTERVAL_S else 0
                if cycles >= MAX_MAINTENANCE_CYCLES or rapid_cycles >= MAX_RAPID_MAINTENANCE:
                    print(
                        f"Stopping charger maintenance loop after {cycles} cycles "
                        f"({rapid_cycles} rapid, last elapsed {elapsed:.1f}s) on IRQ {wakeup_irq}",
                        file=sys.stderr,
                        flush=True,
                    )
                    return 0

                apply_usb_sleep_policy("prepare")
                # Wait for resumed drivers' wakeup sources before arming the next sleep.
                count = Path("/sys/power/wakeup_count").read_text()
                current = read_irqs()
                if inputs.active() or not maintenance_wakeup(before, current, wakeup_irq, summary_action):
                    return 0
                try:
                    Path("/sys/power/wakeup_count").write_text(count)
                except OSError as error:
                    if error.errno != errno.EINVAL:
                        raise
                    print("A new wakeup event arrived before suspend", flush=True)
                    return 0

                actions = ",".join(sorted(after[wakeup_irq].actions))
                print(f"Charger maintenance on IRQ {wakeup_irq} ({actions}); suspending again", flush=True)
                before = current
    finally:
        apply_usb_sleep_policy("restore")
        restore_nfc_sleep(nfc_saved)


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        print(f"Suspend maintenance failed: {error}", file=sys.stderr)
        sys.exit(1)
