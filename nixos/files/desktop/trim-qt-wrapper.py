#!/usr/bin/env python3
"""Rebuild a thin shell wrapper from a nixpkgs makeCWrapper binary without XDG_DATA_DIRS."""

import os
import shlex
import sys


def main() -> int:
    if len(sys.argv) != 4:
        raise SystemExit(f"Usage: {sys.argv[0]} <wrapped-bin> <shell> <output>")

    src, shell, dst = sys.argv[1], sys.argv[2], sys.argv[3]
    real = os.path.realpath(src)
    with open(real, "rb") as f:
        data = f.read().decode("latin1")

    idx = data.find("makeCWrapper")
    if idx == -1:
        raise SystemExit(f"Expected makeCWrapper in {real}")
    block = data[idx:].split("\x00")[0]

    tokens = shlex.split(block.replace("\\\n", " "), comments=True)
    if len(tokens) < 2 or tokens[0] != "makeCWrapper":
        raise SystemExit(f"Invalid makeCWrapper header in {real}")
    target = tokens[1]

    lines = [f"#!{shell}"]
    prefixes: dict[str, list[str]] = {}
    suffixes: dict[str, list[str]] = {}
    sets: dict[str, str] = {}
    defaults: dict[str, str] = {}

    i = 2
    while i < len(tokens):
        flag = tokens[i]
        if flag == "--inherit-argv0":
            i += 1
        elif flag in ("--prefix", "--suffix"):
            if i + 3 >= len(tokens):
                raise SystemExit(f"Incomplete {flag} arguments in {real}")
            var, sep, val = tokens[i + 1], tokens[i + 2], tokens[i + 3]
            i += 4
            if var == "XDG_DATA_DIRS":
                continue
            target_map = prefixes if flag == "--prefix" else suffixes
            items = target_map.setdefault(var, [])
            for entry in val.split(sep or ":"):
                if entry and entry not in items:
                    items.append(entry)
        elif flag in ("--set", "--set-default"):
            if i + 2 >= len(tokens):
                raise SystemExit(f"Incomplete {flag} arguments in {real}")
            var, val = tokens[i + 1], tokens[i + 2]
            i += 3
            if var == "XDG_DATA_DIRS":
                continue
            if flag == "--set":
                sets[var] = val
            else:
                defaults[var] = val
        else:
            raise SystemExit(f"Unsupported wrapper flag {flag} in {real}")

    for var, items in prefixes.items():
        if var == "QT_PLUGIN_PATH" and "/run/current-system/sw/lib/qt-6/plugins" not in items:
            items.append("/run/current-system/sw/lib/qt-6/plugins")
        elif var == "NIXPKGS_QT6_QML_IMPORT_PATH" and "/run/current-system/sw/lib/qt-6/qml" not in items:
            items.append("/run/current-system/sw/lib/qt-6/qml")
        joined = ":".join(items)
        lines.append("export " + var + "=" + shlex.quote(joined) + '"${' + var + ':+:$' + var + '}"')
    for var, items in suffixes.items():
        joined = ":".join(items)
        lines.append("export " + var + '="${' + var + ':+$' + var + ':}"' + shlex.quote(joined))
    for var, val in sets.items():
        lines.append("export " + var + "=" + shlex.quote(val))
    for var, val in defaults.items():
        lines.append('if [ -z "${' + var + ':-}" ]; then export ' + var + "=" + shlex.quote(val) + "; fi")
    if "NIXPKGS_QT6_QML_IMPORT_PATH" in prefixes:
        lines.append('export QML2_IMPORT_PATH="$NIXPKGS_QT6_QML_IMPORT_PATH${QML2_IMPORT_PATH:+:$QML2_IMPORT_PATH}"')
    lines.append(f'exec {shlex.quote(target)} "$@"')

    with open(dst, "w", encoding="utf-8") as f:
        f.write("\n".join(lines) + "\n")
    os.chmod(dst, 0o755)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
