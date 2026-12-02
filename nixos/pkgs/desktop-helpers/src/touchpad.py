#!/usr/bin/python3
"""Use the touchscreen as a touchpad handled by libinput with dynamic screen orientation.

The touchscreen is grabbed and its contacts are forwarded to a virtual
touchpad, so libinput and KWin provide pointer motion, tap-to-click,
tap-and-drag, scrolling and touchpad gestures, all configurable in the
system settings. The Assistant key controls the on-screen keyboard and
switches between touchpad mode and direct touch. Display orientation and
keyboard visibility come directly from KWin's org.alphaplus.KWinHelper
D-Bus interface.
"""

from contextlib import ExitStack
import glob
import logging
import os
import signal
import struct
import sys
import time

import libevdev

from kwin_helper import KWinHelperClient, TRANSFORMS
from screen_lock import ScreenLockMonitor

DOUBLE_PRESS_TIMEOUT_MS = 300
POWER_KEY_SYNC_TIMEOUT_MS = 500
GRAB_DELAY = 0.15
TOUCHPAD_RESOLUTION = 45
BLANK_SUPPRESSION_TIMEOUT = 1.2
VIRTUAL_NAME = "LG G8 Touchpad"
INPUT_EVENT = struct.Struct("llHHi")
OSK_BUS_NAME = "fyi.fortime.Fcitx5Osk"
OSK_OBJECT_PATH = "/fyi/fortime/Fcitx5Osk/Controller"
OSK_INTERFACE = "fyi.fortime.Fcitx5Osk.Controller1"


def is_display_on():
    for path in sorted(glob.glob("/sys/class/drm/card*-DSI-1/dpms")):
        with open(path, "r") as f:
            return f.read().strip().lower() == "on"
    raise RuntimeError("DSI-1 DPMS attribute is unavailable")


def is_virtual_input(path):
    # uinput devices (Sunshine, our own touchpad) live under /sys/devices/virtual.
    sysfs = os.path.realpath(os.path.join("/sys/class/input", os.path.basename(path)))
    return sysfs.startswith("/sys/devices/virtual/")


def find_touchscreen(paths, InputDevice, ecodes):
    candidates = []
    for path in paths:
        if is_virtual_input(path):
            continue
        try:
            device = InputDevice(path)
        except OSError:
            continue
        capabilities = device.capabilities(absinfo=False)
        axes = set(capabilities.get(ecodes.EV_ABS, []))
        if {ecodes.ABS_MT_POSITION_X, ecodes.ABS_MT_POSITION_Y,
                ecodes.ABS_MT_SLOT, ecodes.ABS_MT_TRACKING_ID} <= axes:
            candidates.append(device)
        else:
            device.close()
    if not candidates:
        raise RuntimeError("No touchscreen found")
    selected = next((d for d in candidates if "touchscreen" in d.name.lower()), candidates[0])
    for candidate in candidates:
        if candidate is not selected:
            candidate.close()
    return selected


def find_key_device(paths, InputDevice, ecodes, name, code):
    for path in paths:
        try:
            device = InputDevice(path)
        except OSError:
            continue
        if device.name == name and code in device.capabilities(absinfo=False).get(ecodes.EV_KEY, []):
            return device
        device.close()
    return None


class Touchpad:
    def __init__(self, device, ecodes, UInput, AbsInfo, raw_x_max, raw_y_max,
                 initial_transform="Normal", glib=None):
        self.device = device
        self.source = libevdev.Device(open(device.fd, "rb", buffering=0, closefd=False))
        self.slots = self.source.slots
        self.ecodes = ecodes
        self.UInput = UInput
        self.AbsInfo = AbsInfo
        self.GLib = glib
        self.raw_x_max = raw_x_max
        self.raw_y_max = raw_y_max
        self.current_transform = initial_transform or "Normal"
        self.virtual = self._create_virtual()
        self.grabbed = False
        self.enabled = True
        self.locked = False
        self.grab_when_released = False
        self.grab_timer_source = None
        self.suppression_timer_source = None
        self.contacts = self.read_contacts()
        self.cancelled = False
        self.forwarded = {}
        self.suppressed_until = 0.0
        self.suppress_wait_release = False
        self.grabbed_for_suppression = False
        self.keyboard_shown = False
        self.restore_touchpad = False
        self.on_virtual_replaced = None
        self.on_keyboard_toggle = None

    def _glib(self):
        if self.GLib is None:
            from gi.repository import GLib
            self.GLib = GLib
        return self.GLib

    def _cancel_grab_timer(self):
        if self.grab_timer_source is not None:
            self._glib().source_remove(self.grab_timer_source)
            self.grab_timer_source = None

    def _cancel_suppression_timer(self):
        if self.suppression_timer_source is not None:
            self._glib().source_remove(self.suppression_timer_source)
            self.suppression_timer_source = None

    def _create_virtual(self):
        is_landscape = self.current_transform in ("Rotated270", "Rotated90")
        width = self.raw_y_max if is_landscape else self.raw_x_max
        height = self.raw_x_max if is_landscape else self.raw_y_max
        return self.UInput(
            {
                self.ecodes.EV_ABS: [
                    (self.ecodes.ABS_X, self.AbsInfo(0, 0, width, 0, 0, TOUCHPAD_RESOLUTION)),
                    (self.ecodes.ABS_Y, self.AbsInfo(0, 0, height, 0, 0, TOUCHPAD_RESOLUTION)),
                    (self.ecodes.ABS_MT_SLOT, self.AbsInfo(0, 0, len(self.slots) - 1, 0, 0, 0)),
                    (self.ecodes.ABS_MT_TRACKING_ID, self.AbsInfo(0, 0, 65535, 0, 0, 0)),
                    (self.ecodes.ABS_MT_POSITION_X, self.AbsInfo(0, 0, width, 0, 0, TOUCHPAD_RESOLUTION)),
                    (self.ecodes.ABS_MT_POSITION_Y, self.AbsInfo(0, 0, height, 0, 0, TOUCHPAD_RESOLUTION)),
                ],
                self.ecodes.EV_KEY: [
                    self.ecodes.BTN_LEFT, self.ecodes.BTN_RIGHT, self.ecodes.BTN_MIDDLE,
                    self.ecodes.BTN_TOUCH, self.ecodes.BTN_TOOL_FINGER,
                    self.ecodes.BTN_TOOL_DOUBLETAP, self.ecodes.BTN_TOOL_TRIPLETAP,
                    self.ecodes.BTN_TOOL_QUADTAP,
                ],
            },
            name=VIRTUAL_NAME,
            input_props=[self.ecodes.INPUT_PROP_POINTER],
        )

    def set_transform(self, transform):
        if not transform or transform == self.current_transform:
            return
        if transform not in TRANSFORMS:
            raise ValueError(f"Unsupported touchpad transform: {transform}")
        self.current_transform = transform
        # Removing the device cancels pending libinput gestures before remapping.
        self.cancel_gesture()
        logging.info("Touchpad orientation updated to %s", transform)

    def transform_coordinates(self, raw_x, raw_y):
        t = self.current_transform
        if t == "Rotated90":
            # Inverted landscape: notch on right, bottom on left
            return self.raw_y_max - raw_y, raw_x
        elif t == "Normal":
            # Normal portrait: notch on top, bottom on bottom
            return raw_x, raw_y
        elif t == "Rotated180":
            # Inverted portrait: notch on bottom, bottom on top
            return self.raw_x_max - raw_x, self.raw_y_max - raw_y
        else:
            # Default / Rotated270: standard landscape, notch on left, bottom on right
            return raw_y, self.raw_x_max - raw_x

    def grab(self):
        if self.enabled and not self.locked and not self.grabbed:
            self.device.grab()
            self.grabbed = True

    def ungrab(self):
        if self.grabbed:
            self.device.ungrab()
            self.grabbed = False

    def set_enabled(self, enabled):
        enabled = bool(enabled)
        if enabled == self.enabled:
            return
        self.enabled = enabled
        self.grab_when_released = False
        self._cancel_grab_timer()
        if enabled:
            # Give KWin time to consume the finger lifts before taking the device.
            self.schedule_grab()
            logging.info("Touchpad mode enabled")
        else:
            self.release()
            if not self.grabbed_for_suppression:
                self.ungrab()
            logging.info("Touchpad mode disabled")

    def schedule_grab(self):
        self._cancel_grab_timer()
        self.grab_timer_source = self._glib().timeout_add(
            int(GRAB_DELAY * 1000), self.grab_if_enabled
        )

    def grab_if_enabled(self):
        self.grab_timer_source = None
        if self.enabled and not self.locked:
            if self.contacts:
                self.grab_when_released = True
            else:
                self.grab_when_released = False
                self.grab()
        return False

    def set_locked(self, locked):
        locked = bool(locked)
        if locked == self.locked:
            return
        self.locked = locked
        self.grab_when_released = False
        self._cancel_grab_timer()
        self.cancel_gesture()
        if locked:
            if not self.grabbed_for_suppression:
                self.ungrab()
        elif self.enabled:
            self.schedule_grab()
        logging.info("Lock screen direct touch %s", "enabled" if locked else "disabled")

    def on_power_key(self, pressed):
        if not pressed:
            return
        if not is_display_on():
            # Power key requested display wake-up. Clear any leftover suppression.
            self.cancel_suppression()
            self.cancel_gesture()
            return
        now = time.monotonic()
        if now < self.suppressed_until:
            # Rapid consecutive power key press while blanking; cancel suppression.
            self.cancel_suppression()
            self.cancel_gesture()
            return
        # Power key requested display shutdown. Suppress touch until blanking completes
        # and all ongoing/new contacts lift.
        self.suppressed_until = now + BLANK_SUPPRESSION_TIMEOUT
        self.suppress_wait_release = bool(self.contacts)
        if not self.grabbed:
            try:
                self.device.grab()
                self.grabbed = True
                self.grabbed_for_suppression = True
            except OSError:
                pass
        self.cancel_gesture()
        self._cancel_suppression_timer()
        self.suppression_timer_source = self._glib().timeout_add(
            int(BLANK_SUPPRESSION_TIMEOUT * 1000), self._on_suppression_timeout
        )

    def _on_suppression_timeout(self):
        self.suppression_timer_source = None
        if self.suppressed_until > 0 and time.monotonic() >= self.suppressed_until:
            if not self.contacts:
                self.cancel_suppression()
            else:
                self.suppress_wait_release = True
        return False

    def cancel_suppression(self):
        self._cancel_suppression_timer()
        self.suppressed_until = 0.0
        self.suppress_wait_release = False
        if self.grabbed_for_suppression:
            self.grabbed_for_suppression = False
            if self.locked or not self.enabled:
                self.ungrab()

    def is_suppressed(self):
        if self.suppressed_until <= 0:
            return False
        now = time.monotonic()
        if now < self.suppressed_until:
            if self.contacts:
                self.suppress_wait_release = True
            else:
                self.suppress_wait_release = False
            return True
        if self.suppress_wait_release and self.contacts:
            return True
        self.cancel_suppression()
        return False

    def cancel_gesture(self):
        # Include contacts whose frames are still queued on the physical device.
        self.read_frames(forward=False)
        # Device removal cancels libinput's pending taps and drag timers.
        old_path = self.virtual.device.path
        self.virtual.close()
        self.virtual = self._create_virtual()
        if self.on_virtual_replaced:
            self.on_virtual_replaced(old_path, self.virtual.device.path)
        self.forwarded.clear()
        self.cancelled = bool(self.contacts)

    def release(self):
        self.forward({}, (0, 0))

    def on_readable(self, fd, condition):
        self.read_frames(forward=True)
        return True

    def read_contacts(self):
        # The kernel can omit unchanged axes even when a slot gets a new tracking ID.
        contacts = {}
        for index, slot in enumerate(self.slots):
            tracking_id = slot[libevdev.ABS_MT_TRACKING_ID]
            if tracking_id >= 0:
                contacts[index] = (tracking_id, slot[libevdev.ABS_MT_POSITION_X],
                                   slot[libevdev.ABS_MT_POSITION_Y])
        return contacts

    def read_frames(self, forward):
        while True:
            try:
                for event in self.source.events():
                    if event.code == libevdev.SYN_REPORT:
                        self.contacts = self.read_contacts()
                        if forward:
                            self.on_frame((event.sec, event.usec))
                return
            except libevdev.EventsDroppedException:
                for _ in self.source.sync():
                    pass
                self.contacts = self.read_contacts()
                # A missing frame can split a gesture that is still in progress.
                self.cancelled = bool(self.contacts)
                if forward:
                    self.release()
                    self.on_frame((0, 0))

    def on_frame(self, timestamp):
        if not self.contacts and self.grab_when_released:
            self.grab_if_enabled()
        if not self.is_suppressed() and not self.locked:
            if self.cancelled:
                self.cancelled = bool(self.contacts)
            elif self.enabled and self.grabbed:
                self.forward(self.contacts, timestamp)

    def forward(self, contacts, timestamp):
        if contacts == self.forwarded:
            return

        ecodes = self.ecodes
        events = []
        if bool(contacts) != bool(self.forwarded):
            events.append((ecodes.EV_KEY, ecodes.BTN_TOUCH, int(bool(contacts))))
        tools = (None, ecodes.BTN_TOOL_FINGER, ecodes.BTN_TOOL_DOUBLETAP,
                 ecodes.BTN_TOOL_TRIPLETAP, ecodes.BTN_TOOL_QUADTAP)
        old_tool = tools[min(len(self.forwarded), len(tools) - 1)]
        new_tool = tools[min(len(contacts), len(tools) - 1)]
        if old_tool != new_tool:
            if old_tool is not None:
                events.append((ecodes.EV_KEY, old_tool, 0))
            if new_tool is not None:
                events.append((ecodes.EV_KEY, new_tool, 1))

        for slot in sorted(self.forwarded.keys() | contacts.keys()):
            previous = self.forwarded.get(slot)
            current = contacts.get(slot)
            if current == previous:
                continue
            events.append((ecodes.EV_ABS, ecodes.ABS_MT_SLOT, slot))
            old_id = previous[0] if previous else -1
            new_id = current[0] if current else -1
            if old_id != new_id:
                if old_id >= 0:
                    events.append((ecodes.EV_ABS, ecodes.ABS_MT_TRACKING_ID, -1))
                if new_id >= 0:
                    events.append((ecodes.EV_ABS, ecodes.ABS_MT_TRACKING_ID, new_id))
            if current:
                _, raw_x, raw_y = current
                x, y = self.transform_coordinates(raw_x, raw_y)
                events.append((ecodes.EV_ABS, ecodes.ABS_MT_POSITION_X, x))
                events.append((ecodes.EV_ABS, ecodes.ABS_MT_POSITION_Y, y))

        if contacts:
            # The source's single-touch axes follow the oldest active contact.
            raw_x = self.source.value[libevdev.ABS_X]
            raw_y = self.source.value[libevdev.ABS_Y]
            if raw_x is None or raw_y is None:
                _, raw_x, raw_y = next(iter(contacts.values()))
            x, y = self.transform_coordinates(raw_x, raw_y)
            events.append((ecodes.EV_ABS, ecodes.ABS_X, x))
            events.append((ecodes.EV_ABS, ecodes.ABS_Y, y))

        # Keep the hardware cadence when multiple frames arrive in one dispatch.
        events.append((ecodes.EV_SYN, ecodes.SYN_REPORT, 0))
        os.write(self.virtual.fd, b"".join(INPUT_EVENT.pack(*timestamp, *event) for event in events))
        self.forwarded = contacts

    def toggle_mode(self):
        self.restore_touchpad = False
        self.set_enabled(not self.enabled)

    def set_keyboard_shown(self, shown):
        shown = bool(shown)
        if shown == self.keyboard_shown:
            return
        self.keyboard_shown = shown
        if shown:
            if self.enabled:
                self.restore_touchpad = True
                self.set_enabled(False)
        elif self.restore_touchpad:
            self.restore_touchpad = False
            self.set_enabled(True)

    def toggle_keyboard(self):
        if self.on_keyboard_toggle:
            self.on_keyboard_toggle(not self.keyboard_shown)

    def close(self):
        self._cancel_grab_timer()
        self.cancel_suppression()
        self.release()
        self.ungrab()
        try:
            self.virtual.close()
        except Exception:
            pass


class AssistantKey:
    def __init__(self, device, touchpad, ecodes, GLib):
        self.device = device
        self.touchpad = touchpad
        self.ecodes = ecodes
        self.GLib = GLib
        self.single_press_source = None

    def can_activate(self):
        return not self.touchpad.locked and not self.touchpad.is_suppressed()

    def cancel_single_press(self):
        if self.single_press_source is not None:
            self.GLib.source_remove(self.single_press_source)
            self.single_press_source = None

    def on_single_press(self):
        self.single_press_source = None
        if self.can_activate():
            self.touchpad.toggle_keyboard()
        return False

    def on_readable(self, fd, condition):
        while (event := self.device.read_one()) is not None:
            # The board reports the Assistant button as KEY_TV on gpio-keys alongside volume up.
            if event.type != self.ecodes.EV_KEY or event.code != self.ecodes.KEY_TV or event.value != 1:
                continue
            if not self.can_activate():
                self.cancel_single_press()
            elif self.single_press_source is not None:
                self.cancel_single_press()
                self.touchpad.toggle_mode()
            else:
                self.single_press_source = self.GLib.timeout_add(DOUBLE_PRESS_TIMEOUT_MS, self.on_single_press)
        return True

    def close(self):
        self.cancel_single_press()
        self.device.close()


class PowerKeyRelay:
    def __init__(self, device, touchpad, ecodes, UInput, glib=None):
        self.device = device
        self.touchpad = touchpad
        self.ecodes = ecodes
        self.GLib = glib
        self.virtual = UInput({ecodes.EV_KEY: [ecodes.KEY_POWER]}, name="LG G8 Power Key")
        self.grabbed = False
        self.devices = set()
        self.waiting = set()
        self.pending = []
        self.sync_timeout_source = None
        touchpad.on_virtual_replaced = self.touchpad_replaced

    def _cancel_sync_timeout(self):
        if self.sync_timeout_source is not None and self.GLib is not None:
            self.GLib.source_remove(self.sync_timeout_source)
        self.sync_timeout_source = None

    def _arm_sync_timeout(self):
        self._cancel_sync_timeout()
        if self.waiting and self.GLib is not None:
            self.sync_timeout_source = self.GLib.timeout_add(
                POWER_KEY_SYNC_TIMEOUT_MS, self._on_sync_timeout
            )

    def _on_sync_timeout(self):
        self.sync_timeout_source = None
        if self.waiting:
            logging.warning(
                "Timed out waiting for KWin touchpad replacement events %s; forwarding power key",
                sorted(self.waiting),
            )
            self.waiting.clear()
            self.forward_pending()
        return False

    def reset_kwin_state(self):
        self._cancel_sync_timeout()
        self.devices.clear()
        self.waiting.clear()
        self.pending.clear()
        if self.grabbed:
            try:
                self.device.ungrab()
            except OSError:
                pass
            self.grabbed = False

    def touchpad_replaced(self, old_path, new_path):
        if not self.pending:
            return
        old_name = os.path.basename(old_path)
        new_name = os.path.basename(new_path)
        self.waiting.discard(("added", old_name))
        if old_name in self.devices:
            self.waiting.add(("removed", old_name))
        self.waiting.add(("added", new_name))
        self._arm_sync_timeout()

    def grab_if_ready(self):
        names = {os.path.basename(self.virtual.device.path),
                 os.path.basename(self.touchpad.virtual.device.path)}
        if not self.grabbed and names <= self.devices:
            # These queued events have already reached the native power-key device.
            while self.device.read_one() is not None:
                pass
            self.device.grab()
            if self.ecodes.KEY_POWER in self.device.active_keys():
                # Let the native device finish a press that began before takeover.
                self.device.ungrab()
                return
            self.grabbed = True

    def device_added(self, name):
        self.devices.add(name)
        self.grab_if_ready()
        self.waiting.discard(("added", name))
        self.forward_pending()

    def device_removed(self, name):
        self.devices.discard(name)
        self.waiting.discard(("removed", name))
        self.forward_pending()

    def forward_pending(self):
        if self.waiting:
            return
        self._cancel_sync_timeout()
        for value in self.pending:
            self.virtual.write(self.ecodes.EV_KEY, self.ecodes.KEY_POWER, value)
            self.virtual.syn()
        self.pending.clear()

    def on_readable(self, fd, condition):
        while (event := self.device.read_one()) is not None:
            if event.type != self.ecodes.EV_KEY or event.code != self.ecodes.KEY_POWER:
                continue
            if not self.grabbed:
                if event.value == 0:
                    self.grab_if_ready()
                continue
            self.pending.append(event.value)
            if event.value == 1 and not self.waiting:
                self.touchpad.on_power_key(True)
            self.forward_pending()
        return True

    def close(self):
        self._cancel_sync_timeout()
        if self.grabbed:
            try:
                self.device.ungrab()
            except OSError:
                pass
            self.grabbed = False
        self.virtual.close()
        self.device.close()


def main():
    import dbus
    from dbus.mainloop.glib import DBusGMainLoop
    from evdev import AbsInfo, InputDevice, UInput, ecodes, list_devices
    from gi.repository import GLib, GLibUnix

    DBusGMainLoop(set_as_default=True)
    bus = dbus.SessionBus()
    input_paths = list_devices()

    with ExitStack() as stack:
        device = find_touchscreen(input_paths, InputDevice, ecodes)
        stack.callback(device.close)
        device_x_max = device.absinfo(ecodes.ABS_MT_POSITION_X).max
        device_y_max = device.absinfo(ecodes.ABS_MT_POSITION_Y).max

        touchpad = Touchpad(
            device, ecodes, UInput, AbsInfo, device_x_max, device_y_max, "Normal", glib=GLib
        )
        stack.callback(touchpad.close)
        logging.info("Using %s as a touchpad", device.name)

        power_key = find_key_device(input_paths, InputDevice, ecodes, "pm8941_pwrkey", ecodes.KEY_POWER)
        if power_key is None:
            raise RuntimeError("No pm8941 power key found")
        try:
            power = PowerKeyRelay(power_key, touchpad, ecodes, UInput, glib=GLib)
        except BaseException:
            power_key.close()
            raise
        stack.callback(power.close)

        manager_path = "/org/kde/KWin/InputDevice"
        manager_interface = "org.kde.KWin.InputDeviceManager"
        # KWin processes libinput's final button and scroll events before deviceRemoved.
        for member, callback in (("deviceAdded", power.device_added), ("deviceRemoved", power.device_removed)):
            match = bus.add_signal_receiver(callback, signal_name=member, dbus_interface=manager_interface,
                                            bus_name="org.kde.KWin", path=manager_path)
            stack.callback(match.remove)

        loop = GLib.MainLoop()
        lock_error = None

        def monitoring_failed(error):
            nonlocal lock_error
            logging.error("Screen lock monitoring failed", exc_info=(type(error), error, error.__traceback__))
            lock_error = error
            loop.quit()

        touchpad.set_locked(True)
        monitor = ScreenLockMonitor(bus, lambda locked: touchpad.set_locked(locked is None or locked),
                                    monitoring_failed)
        stack.callback(monitor.close)

        def on_kwin_owner(owner):
            if not owner:
                power.reset_kwin_state()
                return
            try:
                properties = dbus.Interface(
                    bus.get_object(owner, manager_path, introspect=False),
                    "org.freedesktop.DBus.Properties",
                )
                power.devices = set(properties.Get(manager_interface, "devicesSysNames"))
                power.grab_if_ready()
            except dbus.DBusException as error:
                logging.warning("Failed to query KWin input devices: %s", error)

        def toggle_keyboard(show):
            try:
                controller = dbus.Interface(
                    bus.get_object(OSK_BUS_NAME, OSK_OBJECT_PATH, introspect=False),
                    OSK_INTERFACE,
                )
                if show:
                    controller.ForceShow()
                else:
                    controller.ForceHide()
            except dbus.DBusException as error:
                logging.warning("Failed to %s on-screen keyboard: %s", "show" if show else "hide", error)

        touchpad.on_keyboard_toggle = toggle_keyboard
        helper = KWinHelperClient(
            bus,
            GLib,
            on_transform=touchpad.set_transform,
            on_keyboard=touchpad.set_keyboard_shown,
            on_kwin_owner=on_kwin_owner,
        )
        stack.callback(helper.close)

        GLibUnix.fd_add_full(GLib.PRIORITY_DEFAULT, device.fd, GLib.IO_IN, touchpad.on_readable)
        GLibUnix.fd_add_full(GLib.PRIORITY_HIGH, power_key.fd, GLib.IO_IN, power.on_readable)
        assistant_device = find_key_device(input_paths, InputDevice, ecodes, "gpio-keys", ecodes.KEY_TV)
        if assistant_device is not None:
            assistant_key = AssistantKey(assistant_device, touchpad, ecodes, GLib)
            stack.callback(assistant_key.close)
            GLibUnix.fd_add_full(GLib.PRIORITY_DEFAULT, assistant_device.fd, GLib.IO_IN, assistant_key.on_readable)
        else:
            logging.warning("No Assistant key found")
        for signum in (signal.SIGTERM, signal.SIGINT):
            GLibUnix.signal_add(GLib.PRIORITY_DEFAULT, signum, lambda: (loop.quit(), False)[1])

        touchpad.grab_if_enabled()
        loop.run()
        if lock_error:
            raise lock_error
    return 0


if __name__ == "__main__":
    logging.basicConfig(level=logging.INFO, format="%(levelname)s: %(message)s")
    sys.exit(main())
