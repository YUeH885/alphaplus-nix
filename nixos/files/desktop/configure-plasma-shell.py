#!/usr/bin/env python3
"""Generate the LM-G820N Plasma shell with touch-friendly lock screen activation."""

from pathlib import Path
import shutil
import sys


if len(sys.argv) != 3:
    raise SystemExit(f"Usage: {sys.argv[0]} <plasma-shell-source-dir> <output-dir>")

source = Path(sys.argv[1])
target = Path(sys.argv[2])
ui = (source / "contents/lockscreen/LockScreenUi.qml").read_text(encoding="utf-8")
keyboard = (
    "Keyboards.KWinVirtualKeyboard.visible"
    if "Keyboards.KWinVirtualKeyboard.visible" in ui
    else "inputPanel.keyboardActive"
)
changes = {
    f"property bool blockUI: containsMouse && (mainStack.depth > 1 || mainBlock.mainPasswordBox.text.length > 0 || {keyboard})":
        f"property bool blockUI: {keyboard} || (containsMouse && (mainStack.depth > 1 || mainBlock.mainPasswordBox.text.length > 0))",
    "uiVisible = seenPositionChange;": "uiVisible = uiVisible || seenPositionChange;",
}
if keyboard == "inputPanel.keyboardActive":
    changes["        onExited: {\n            uiVisible = false;\n        }\n"] = ""
for before, after in changes.items():
    if ui.count(before) != 1:
        raise RuntimeError("Unsupported Plasma lock screen activation handler")
    ui = ui.replace(before, after)

if target.exists():
    shutil.rmtree(target)
shutil.copytree(source, target, copy_function=shutil.copyfile)
for path in [target, *target.rglob("*")]:
    if not path.is_symlink():
        path.chmod(0o755 if path.is_dir() else 0o644)
(target / "contents/lockscreen/LockScreenUi.qml").write_text(ui, encoding="utf-8")
