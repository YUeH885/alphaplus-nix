#!/usr/bin/env bash
set -Eeuo pipefail
export LC_ALL=C

ROOT=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
TARGET=${1:-${SSH_TARGET:-alphaplus}}
if [[ "$TARGET" != *@* ]]; then
	TARGET="root@$TARGET"
fi
DEFAULT_FLAKE_TARGET=alphaplus
if [[ $(uname -m) == x86_64 ]]; then
	DEFAULT_FLAKE_TARGET=alphaplus-cross
fi
FLAKE_TARGET=${2:-${FLAKE_TARGET:-$DEFAULT_FLAKE_TARGET}}
FLAKE_TARGET=${FLAKE_TARGET##*#}
SUBSTITUTER=${SUBSTITUTER-ssh-ng://$TARGET}

if ! command -v nixos-rebuild >/dev/null; then
	echo "nixos-rebuild is required on the workstation" >&2
	exit 127
fi

LINUX_OVERRIDE_ARGS=()
if [[ -e "$ROOT/source/linux/.git" ]]; then
	LINUX_OVERRIDE_ARGS=(--override-input linux-src "git+file://$ROOT/source/linux?shallow=1")
fi

echo "=== Deploying NixOS configuration to $TARGET (#$FLAKE_TARGET) ==="
if [[ -n "$SUBSTITUTER" ]]; then
	if target_system=$(ssh -n -- "$TARGET" 'readlink -e /run/current-system') &&
		[[ "$target_system" == /nix/store/* ]]; then
		echo "=== Seeding local store from $SUBSTITUTER ==="
		copy_args=(--from "$SUBSTITUTER")
		if [[ ${SEED_NO_CHECK_SIGS:-0} == 1 ]]; then
			copy_args+=(--no-check-sigs)
		fi
		# Copy as the caller so SSH can use the caller's configuration.
		nix copy "${copy_args[@]}" -- "$target_system" ||
			echo "=== Failed to seed local store; continuing with local build ===" >&2
	else
		echo "=== Target system closure unavailable; skipping store seeding ===" >&2
	fi
fi
# Use the workstation executable even when the target's version is for aarch64.
nixos-rebuild switch --no-reexec --cores 0 --option extra-platforms "" --option builders "${NIX_BUILDERS:-}" \
	"${LINUX_OVERRIDE_ARGS[@]}" --flake "$ROOT#$FLAKE_TARGET" --target-host "$TARGET"
