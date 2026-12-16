#!/usr/bin/python3
"""Continue a systemd suspend request after battery or charger maintenance wakeups."""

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
    "wdog-bark", "wdog-snarl", "bat-temp", "batt-temp-delta", "temp-change",
    "usbin-icl-change", "chg-state-change", "temperature-change", "msoc-delta",
})
# IPA shares one IRQ across RX wakeups and ordinary post-resume TX traffic, so
# concurrent IPA wakeups are tracked via /sys/class/wakeup/*/wakeup_count
# (which only increments while events_check_enabled is set during suspend).
EXTERNAL_ACTIONS = frozenset({
    "pm8xxx_rtc_alarm", "dwc3", "dp_hs_phy_irq", "dm_hs_phy_irq", "ss_phy_irq",
})
WAKEUP_SOURCE_DRIVERS = frozenset({"ipa"})
INPUT_EVENT = struct.Struct("llHHi")
EV_KEY, EV_REL, EV_ABS, EV_SW = 1, 2, 3, 5
ABS_MT_TRACKING_ID = 0x39
USB_SLEEP_POLICY = "@usb_sleep_policy@"
BUSCTL = "@busctl@"
NEARD_SERVICE = "org.neard"
NEARD_ADAPTER_IFACE = "org.neard.Adapter"
# PM8150B wdog-snarl fires every 8s while plugged in; keep threshold below 8s
# while still aborting genuine rapid wakeup storms.
MIN_MAINTENANCE_INTERVAL_S = 5.0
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


def read_external_wakeup_counts(wakeup_root=Path("/sys/class/wakeup")):
    counts = {}
    try:
        entries = list(wakeup_root.iterdir())
    except OSError:
        return counts
    for entry in entries:
        try:
            if (entry / "device" / "driver").resolve(strict=True).name not in WAKEUP_SOURCE_DRIVERS:
                continue
            name = (entry / "name").read_text().strip()
            counts[name] = int((entry / "wakeup_count").read_text().strip())
        except (OSError, ValueError):
            continue
    return counts


def external_wakeup_changed(before_wakeups, after_wakeups):
    return any(
        count > before_wakeups.get(name, 0)
        for name, count in after_wakeups.items()
    )


def maintenance_wakeup(
    before, after, wakeup_irq, summary_action, *,
    aborted=False, before_wakeups=None, after_wakeups=None,
):
    if (before_wakeups is not None and after_wakeups is not None
            and external_wakeup_changed(before_wakeups, after_wakeups)):
        return False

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

    if wakeup_irq is not None:
        source = changed.get(wakeup_irq)
        if source is None or not maintenance(source):
            return False
    elif not aborted or not any(maintenance(irq) for irq in changed.values()):
        return False

    # pm_wakeup_irq records only the first IRQ; preserve concurrent RTC/IPA/USB
    # wakes whose IRQ wakeup state is disarmed or policy-managed outside sleep.
    for number, irq in changed.items():
        if irq.actions & EXTERNAL_ACTIONS:
            return False
        was_wakeup = number in before and before[number].wakeup
        if (irq.wakeup or was_wakeup) and not maintenance(irq):
            return False
    return True


def wakeup_aborted_suspend(before, after, wakeup_irq, count_changed, inputs_active):
    if inputs_active or count_changed or wakeup_irq is not None:
        return True
    for number, irq in after.items():
        if number not in before or irq.count != before[number].count:
            was_wakeup = number in before and before[number].wakeup
            if irq.wakeup or was_wakeup or (irq.actions & EXTERNAL_ACTIONS):
                return True
    return False


def maintenance_label(before, after, wakeup_irq):
    if wakeup_irq is not None and wakeup_irq in after:
        actions = ",".join(sorted(after[wakeup_irq].actions))
        return f"IRQ {wakeup_irq} ({actions})"
    actions = sorted({
        action
        for number, irq in after.items()
        if number not in before or irq.count != before[number].count
        for action in irq.actions
        if action in MAINTENANCE_ACTIONS
    })
    return f"aborted suspend ({','.join(actions)})"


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
            wakeup_count = Path("/sys/power/wakeup_count")
            count = wakeup_count.read_text()
            before = read_irqs()
            before_wakeups = read_external_wakeup_counts()
            rapid_cycles = 0
            while True:
                try:
                    wakeup_count.write_text(count)
                except OSError as error:
                    if error.errno != errno.EINVAL:
                        raise
                    print("A new wakeup event arrived before suspend", flush=True)
                    return 0

                started = time.clock_gettime(time.CLOCK_BOOTTIME)
                result = subprocess.run(["/usr/lib/systemd/systemd-sleep", "suspend"], check=False)
                elapsed = time.clock_gettime(time.CLOCK_BOOTTIME) - started
                wakeup_irq = read_wakeup_irq()
                after = read_irqs()
                after_wakeups = read_external_wakeup_counts()
                active = inputs.active()
                aborted = result.returncode != 0
                if aborted:
                    # With SuspendState=mem, -EBUSY from wakeup_count or a driver abort
                    # causes systemd-sleep to exit non-zero rather than falling back.
                    count_changed = wakeup_count.read_text() != count
                    if not wakeup_aborted_suspend(before, after, wakeup_irq, count_changed, active):
                        raise subprocess.CalledProcessError(result.returncode, result.args)

                if active or not maintenance_wakeup(
                    before, after, wakeup_irq, summary_action,
                    aborted=aborted, before_wakeups=before_wakeups, after_wakeups=after_wakeups,
                ):
                    if aborted:
                        print(f"Suspend aborted by wakeup event (IRQ {wakeup_irq})", flush=True)
                    else:
                        print(f"Suspend completed on wakeup IRQ {wakeup_irq}", flush=True)
                    return 0

                label = maintenance_label(before, after, wakeup_irq)
                rapid_cycles = rapid_cycles + 1 if elapsed < MIN_MAINTENANCE_INTERVAL_S else 0
                if rapid_cycles >= MAX_RAPID_MAINTENANCE:
                    print(
                        f"Stopping PMIC maintenance loop after {rapid_cycles} rapid wakeups "
                        f"(last elapsed {elapsed:.1f}s) on {label}",
                        file=sys.stderr,
                        flush=True,
                    )
                    return 0

                apply_usb_sleep_policy("prepare")
                # Wait for resumed drivers' wakeup sources before arming the next sleep.
                count = wakeup_count.read_text()
                current = read_irqs()
                current_wakeups = read_external_wakeup_counts()
                if inputs.active() or not maintenance_wakeup(
                    before, current, wakeup_irq, summary_action,
                    aborted=aborted, before_wakeups=before_wakeups, after_wakeups=current_wakeups,
                ):
                    print(
                        f"Stopping PMIC maintenance loop after {label}: "
                        "new wakeup event arrived before re-suspend",
                        flush=True,
                    )
                    return 0

                print(f"PMIC maintenance on {label}; suspending again", flush=True)
                before = current
                before_wakeups = current_wakeups
    finally:
        apply_usb_sleep_policy("restore")
        restore_nfc_sleep(nfc_saved)


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        print(f"Suspend maintenance failed: {error}", file=sys.stderr)
        sys.exit(1)
