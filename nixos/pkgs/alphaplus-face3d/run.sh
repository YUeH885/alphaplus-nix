set -eu

base=/run/alphaplus-face3d
root=$base/root

mkdir -p "$root/apex/com.android.runtime" "$root/apex/com.android.vndk.v30" \
  "$root/vendor" "$root/system" "$root/proc" "$root/dev/dma_heap" \
  "$root/mnt/vendor/persist-lg/tof" "$root/shim" "$base/system-root"
mount -t ext4 -o ro,noload /dev/disk/by-partlabel/vendor_b "$root/vendor"
mount -t ext4 -o ro,noload /dev/disk/by-partlabel/system_b "$base/system-root"
mount --bind "$base/system-root/system" "$root/system"
mount --bind "$root/system/apex/com.android.runtime" "$root/apex/com.android.runtime"
mount --bind "$root/system/apex/com.android.vndk.current" "$root/apex/com.android.vndk.v30"
mount --bind @android@ "$root/shim"
mount --bind /dev/dma_heap "$root/dev/dma_heap"
for device in null tee0; do
  touch "$root/dev/$device"
  mount --bind "/dev/$device" "$root/dev/$device"
done
mount -t proc -o ro,nosuid,nodev,noexec proc "$root/proc"

mkdir -p "$base/factory-persist"
mount -t ext4 -o ro,noload /dev/disk/by-partlabel/drm "$base/factory-persist"
if [ ! -f "$base/factory-persist/tof/pmd.spc" ]; then
  echo "The factory ToF calibration file is missing" >&2
  exit 1
fi
calibration="$root/mnt/vendor/persist-lg/tof/pmd.spc"
touch "$calibration"
mount --bind "$base/factory-persist/tof/pmd.spc" "$calibration"
umount "$base/factory-persist"

rfsa="$base/rfsa"
mkdir -p "$rfsa/dsp/cdsp"
mount --bind "$root/vendor/lib/rfsa/adsp" "$rfsa/dsp/cdsp"

exec hexagonrpcd -f /dev/fastrpc-cdsp-secure -d cdsp \
  -c /usr/share/qcom/sm8150/LG/alphaplus/dsp/cdsp/fastrpc_shell_3 \
  -R "$rfsa" -p @client@
