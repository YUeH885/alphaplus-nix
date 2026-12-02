#!/usr/bin/env python3
"""Create the device's Breeze SDDM theme variant without changing packaged files."""

from pathlib import Path
import shutil
import sys


if len(sys.argv) != 3:
    raise SystemExit(f"Usage: {sys.argv[0]} <breeze-source-dir> <output-dir>")

source = Path(sys.argv[1])
target = Path(sys.argv[2])
main = (source / "Main.qml").read_text(encoding="utf-8")
for capability in ("canHibernate", "canSuspend", "canReboot", "canPowerOff"):
    line = f"enabled: sddm.{capability}"
    if line not in main:
        raise SystemExit(f"Unsupported Breeze theme: missing {line}")
    main = main.replace(line, f"visible: sddm.{capability}\n                        {line}")

if target.exists():
    shutil.rmtree(target)
shutil.copytree(source, target, copy_function=shutil.copyfile)
for path in [target, *target.rglob("*")]:
    if not path.is_symlink():
        path.chmod(0o755 if path.is_dir() else 0o644)
(target / "Main.qml").write_text(main, encoding="utf-8")
