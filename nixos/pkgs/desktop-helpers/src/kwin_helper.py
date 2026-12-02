"""Session D-Bus client for org.alphaplus.KWinHelper."""

import logging

KWIN_BUS_NAME = "org.kde.KWin"
HELPER_OBJECT_PATH = "/org/alphaplus/KWinHelper"
HELPER_INTERFACE = "org.alphaplus.KWinHelper"
TRANSFORMS = frozenset({"Normal", "Rotated90", "Rotated180", "Rotated270"})
RETRY_DELAY_MS = 200
MAX_ATTACH_RETRIES = 25


class KWinHelperClient:
    """Tracks panel orientation, OSK visibility, and KWin ownership via D-Bus."""

    def __init__(self, bus, glib, on_transform=None, on_keyboard=None, on_kwin_owner=None):
        self.bus = bus
        self.glib = glib
        self.on_transform = on_transform
        self.on_keyboard = on_keyboard
        self.on_kwin_owner = on_kwin_owner
        self.owner = ""
        self.transform = "Normal"
        self.keyboard_shown = False
        self._retry_source = None
        self._retry_count = 0
        self._matches = []
        self._owner_watch = None

        self._matches.append(
            bus.add_signal_receiver(
                self._on_panel_transform_changed,
                signal_name="PanelTransformChanged",
                dbus_interface=HELPER_INTERFACE,
                bus_name=KWIN_BUS_NAME,
                path=HELPER_OBJECT_PATH,
            )
        )
        self._matches.append(
            bus.add_signal_receiver(
                self._on_keyboard_shown_changed,
                signal_name="KeyboardShownChanged",
                dbus_interface=HELPER_INTERFACE,
                bus_name=KWIN_BUS_NAME,
                path=HELPER_OBJECT_PATH,
            )
        )
        self._owner_watch = bus.watch_name_owner(KWIN_BUS_NAME, self._on_owner_changed)

    def _cancel_retry(self):
        if self._retry_source is not None:
            self.glib.source_remove(self._retry_source)
            self._retry_source = None

    def _on_panel_transform_changed(self, transform):
        value = str(transform)
        if value not in TRANSFORMS:
            logging.warning("Ignoring unsupported KWin panel transform: %s", value)
            return
        self.transform = value
        if self.on_transform:
            self.on_transform(value)

    def _on_keyboard_shown_changed(self, shown):
        state = bool(shown)
        self.keyboard_shown = state
        if self.on_keyboard:
            self.on_keyboard(state)

    def _on_owner_changed(self, owner):
        self._cancel_retry()
        self._retry_count = 0
        self.owner = str(owner)
        if not self.owner:
            self._on_keyboard_shown_changed(False)
            if self.on_kwin_owner:
                self.on_kwin_owner("")
            return
        if self.on_kwin_owner:
            self.on_kwin_owner(self.owner)
        self._sync_initial_state()

    def _sync_initial_state(self):
        import dbus

        self._retry_source = None
        if not self.owner:
            return False
        try:
            helper = dbus.Interface(
                self.bus.get_object(self.owner, HELPER_OBJECT_PATH, introspect=False),
                HELPER_INTERFACE,
            )
            transform = str(helper.PanelTransform())
            shown = bool(helper.KeyboardShown())
        except dbus.DBusException as error:
            self._retry_count += 1
            if self._retry_count <= MAX_ATTACH_RETRIES:
                self._retry_source = self.glib.timeout_add(RETRY_DELAY_MS, self._sync_initial_state)
            else:
                logging.warning("Could not query org.alphaplus.KWinHelper after %d retries: %s",
                                MAX_ATTACH_RETRIES, error)
            return False

        self._on_panel_transform_changed(transform)
        self._on_keyboard_shown_changed(shown)
        return False

    def close(self):
        self._cancel_retry()
        if self._owner_watch is not None:
            self._owner_watch.cancel()
            self._owner_watch = None
        for match in self._matches:
            match.remove()
        self._matches.clear()
