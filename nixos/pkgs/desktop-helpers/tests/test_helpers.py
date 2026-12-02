#!/usr/bin/env python3
"""Unit tests for desktop-helpers (touchpad and audio-orientation)."""

import importlib.util
from pathlib import Path
import sys
import types
import unittest

SRC_DIR = Path(__file__).resolve().parent.parent / "src"
sys.path.insert(0, str(SRC_DIR))


def _load_module(name, filename):
    spec = importlib.util.spec_from_file_location(name, SRC_DIR / filename)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


# Stub libevdev so pure logic tests run without hardware devices.
if "libevdev" not in sys.modules:
    stub = types.ModuleType("libevdev")
    stub.ABS_MT_TRACKING_ID = 0x39
    stub.ABS_MT_POSITION_X = 0x35
    stub.ABS_MT_POSITION_Y = 0x36
    stub.ABS_X = 0x00
    stub.ABS_Y = 0x01
    stub.SYN_REPORT = 0
    stub.EventsDroppedException = type("EventsDroppedException", (Exception,), {})
    sys.modules["libevdev"] = stub

touchpad_mod = _load_module("touchpad_mod", "touchpad.py")
audio_mod = _load_module("audio_mod", "audio-orientation.py")


class FakeGLib:
    def __init__(self):
        self.next_id = 1
        self.timers = {}

    def timeout_add(self, delay_ms, cb):
        tid = self.next_id
        self.next_id += 1
        self.timers[tid] = (delay_ms, cb)
        return tid

    def source_remove(self, tid):
        self.timers.pop(tid, None)
        return True

    def fire_all(self):
        for tid in list(self.timers):
            entry = self.timers.pop(tid, None)
            if entry is not None:
                entry[1]()


class FakeUInput:
    counter = 0

    def __init__(self, caps, name=""):
        FakeUInput.counter += 1
        self.device = types.SimpleNamespace(path=f"/dev/input/event{100 + FakeUInput.counter}")
        self.written = []
        self.closed = False

    def write(self, etype, code, val):
        self.written.append((etype, code, val))

    def syn(self):
        pass

    def close(self):
        self.closed = True


class FakeDevice:
    def __init__(self):
        self.events = []
        self.grabbed = False
        self.closed = False

    def read_one(self):
        return self.events.pop(0) if self.events else None

    def grab(self):
        self.grabbed = True

    def ungrab(self):
        self.grabbed = False

    def active_keys(self):
        return []

    def close(self):
        self.closed = True


class PowerKeyRelayTest(unittest.TestCase):
    def setUp(self):
        self.ecodes = types.SimpleNamespace(EV_KEY=1, KEY_POWER=116)
        self.glib = FakeGLib()
        self.dev = FakeDevice()
        self.tp = types.SimpleNamespace(
            virtual=types.SimpleNamespace(device=types.SimpleNamespace(path="/dev/input/event50")),
            on_virtual_replaced=None,
        )
        self.tp.on_power_key = lambda pressed: self.tp.on_virtual_replaced(
            "/dev/input/event50", "/dev/input/event51"
        )
        self.relay = touchpad_mod.PowerKeyRelay(
            self.dev, self.tp, self.ecodes, FakeUInput, glib=self.glib
        )
        self.relay.devices = {
            "event50",
            self.relay.virtual.device.path.split("/")[-1],
        }
        self.relay.grab_if_ready()

    def test_sync_and_forward_when_kwin_reports_replacement(self):
        self.dev.events.append(types.SimpleNamespace(type=1, code=116, value=1))
        self.relay.on_readable(0, 0)
        self.assertEqual(self.relay.waiting, {("removed", "event50"), ("added", "event51")})
        self.assertEqual(self.relay.virtual.written, [])
        self.assertEqual(len(self.glib.timers), 1)

        self.relay.device_removed("event50")
        self.assertEqual(self.relay.virtual.written, [])
        self.relay.device_added("event51")
        self.assertEqual(self.relay.virtual.written, [(1, 116, 1)])
        self.assertEqual(self.glib.timers, {})

    def test_watchdog_breaks_deadlock_when_kwin_drops_events(self):
        self.dev.events.append(types.SimpleNamespace(type=1, code=116, value=1))
        self.relay.on_readable(0, 0)
        self.assertEqual(self.relay.virtual.written, [])
        self.glib.fire_all()
        self.assertEqual(self.relay.waiting, set())
        self.assertEqual(self.relay.virtual.written, [(1, 116, 1)])

    def test_reset_kwin_state_ungrabs_and_clears(self):
        self.dev.events.append(types.SimpleNamespace(type=1, code=116, value=1))
        self.relay.on_readable(0, 0)
        self.relay.reset_kwin_state()
        self.assertFalse(self.relay.grabbed)
        self.assertFalse(self.dev.grabbed)
        self.assertEqual(self.relay.waiting, set())
        self.assertEqual(self.relay.pending, [])
        self.assertEqual(self.glib.timers, {})


class AudioOrientationTest(unittest.TestCase):
    def test_channel_matrices(self):
        self.assertEqual(audio_mod.channel_matrix("Rotated270"), (1.0, 0.0, 0.0, 1.0))
        self.assertEqual(audio_mod.channel_matrix("Rotated90"), (0.0, 1.0, 1.0, 0.0))
        self.assertEqual(audio_mod.channel_matrix("Normal"), (0.5, 0.5, 0.5, 0.5))
        self.assertEqual(audio_mod.channel_matrix("Rotated180"), (0.5, 0.5, 0.5, 0.5))
        with self.assertRaises(ValueError):
            audio_mod.channel_matrix("Invalid")

    def test_pipewire_monitor_buffer_cap_and_utf8_replace(self):
        received = []
        monitor = audio_mod.PipeWireMonitor(received.append, loop=None, process=object())
        # Invalid UTF-8 bytes are safely replaced instead of raising UnicodeDecodeError.
        text = monitor.decoder.decode(b'[{"id": 1, "name": "\xff"}]\n')
        monitor.feed(text)
        self.assertEqual(len(received), 1)
        self.assertEqual(received[0][0]["id"], 1)

        with self.assertRaises(RuntimeError):
            monitor.feed(" " * (audio_mod.MAX_BUFFER_BYTES + 1))


if __name__ == "__main__":
    unittest.main()
