{ lib, pkgs }:

{
  name,
  partLabel,
  srcSubdir,
  targetDir,
  marker,
  mkdirArgs ? [ targetDir ],
  warnOnMountFail ? false,
  postHook ? "",
}:
pkgs.writeShellScript name ''
  set -eu
  ${lib.concatMapStringsSep "\n  " (dir: "${pkgs.coreutils}/bin/mkdir -p ${lib.escapeShellArg dir}") mkdirArgs}

  if [ ! -f ${lib.escapeShellArg marker} ]; then
    dev=${lib.escapeShellArg "/dev/disk/by-partlabel/${partLabel}"}
    if [ -e "$dev" ]; then
      mnt=$(${pkgs.coreutils}/bin/mktemp -d)
      cleanup() {
        ${pkgs.util-linux}/bin/umount "$mnt" 2>/dev/null || true
        ${pkgs.coreutils}/bin/rmdir "$mnt" 2>/dev/null || true
      }
      trap cleanup EXIT
      if ${pkgs.util-linux}/bin/mount -o ro,noatime "$dev" "$mnt"; then
        if [ -d "$mnt/${srcSubdir}" ]; then
          ${pkgs.coreutils}/bin/cp -a "$mnt/${srcSubdir}/." ${lib.escapeShellArg targetDir}/
        fi
        : > ${lib.escapeShellArg marker}
      ${lib.optionalString warnOnMountFail ''
      else
        echo "warning: failed to mount $dev; continuing with defaults" >&2
      ''}
      fi
    fi
  fi
  ${postHook}
''
