{ config, pkgs, lib, ... }:

{
  boot.kernelPackages = pkgs.linuxPackagesFor pkgs.alphaplus-kernel;

  boot.kernelModules = [
    "uinput"
  ];

  # Keep console-ramoops-0 detailed (EMERG..INFO) for sudden warm resets that
  # never reach panic()/kmsg_dump().
  boot.consoleLogLevel = 7;

  boot.kernelParams = [
    "console=tty0"
    "reboot=w"
    "printk.time=1"
    "printk.always_kmsg_dump=1"
  ];

  # CONFIG_MAGIC_SYSRQ and CONFIG_COMPAT are disabled in alphaplus-kernel.config;
  # prefixing with "-" overrides systemd/NixOS defaults to ignore ENOENT.
  boot.kernel.sysctl = {
    "-kernel.sysrq" = 16;
    "-vm.mmap_rnd_compat_bits" = 16;
  };

  boot.blacklistedKernelModules = [ "msm" ];

  systemd.services.alphaplus-gpu-module = {
    description = "Load MSM DRM after the firmware is available";
    wantedBy = [ "graphical.target" ];
    after = [ "local-fs.target" ];
    before = [ "display-manager.service" ];
    serviceConfig = {
      Type = "oneshot";
      ExecStart = "${pkgs.kmod}/bin/modprobe msm";
      RemainAfterExit = true;
    };
  };

  # systemd-pstore overwrites flat ramoops filenames on every boot; move each
  # boot's extracted files into a per-boot history directory before clearing
  # the UFS backup partition so a later reboot never erases an earlier reset log.
  systemd.services.alphaplus-pstore-archive = {
    description = "Archive per-boot ramoops logs extracted by systemd-pstore";
    wantedBy = [ "multi-user.target" ];
    after = [ "systemd-pstore.service" "local-fs.target" ];
    before = [ "alphaplus-pstore-clear.service" ];
    unitConfig.ConditionPathIsDirectory = "/var/lib/systemd/pstore";
    serviceConfig = {
      Type = "oneshot";
      RemainAfterExit = true;
      ExecStart = pkgs.writeShellScript "alphaplus-pstore-archive" ''
        set -euo pipefail
        shopt -s nullglob
        base=/var/lib/systemd/pstore
        files=("$base"/*-ramoops-*)
        [ "''${#files[@]}" -gt 0 ] || exit 0

        boot_id="$(${pkgs.coreutils}/bin/cut -c1-8 /proc/sys/kernel/random/boot_id)"
        stamp="$(${pkgs.coreutils}/bin/date +%Y%m%d-%H%M%S)"
        dest="$base/history/$stamp-$boot_id"

        ${pkgs.coreutils}/bin/mkdir -p "$dest"
        ${pkgs.coreutils}/bin/mv -f -- "''${files[@]}" "$dest/"
        ${pkgs.coreutils}/bin/ln -sfn "history/$stamp-$boot_id" "$base/latest"

        ${pkgs.findutils}/bin/find "$base/history" -mindepth 1 -maxdepth 1 -type d -printf '%f\n' \
          | ${pkgs.coreutils}/bin/sort -r \
          | ${pkgs.coreutils}/bin/tail -n +21 \
          | while IFS= read -r old; do
              ${pkgs.coreutils}/bin/rm -rf -- "$base/history/$old"
            done
      '';
    };
  };

  # LG ABL copies DRAM 0xb0000000..0xb00fffff to the pstore partition on warm
  # reset and U-Boot restores it before booting Linux; clear the partition
  # once systemd-pstore has archived /sys/fs/pstore so logs are not replayed.
  systemd.services.alphaplus-pstore-clear = {
    description = "Clear archived warm-reset pstore backup partition";
    wantedBy = [ "multi-user.target" ];
    requires = [ "dev-disk-by\\x2dpartlabel-pstore.device" ];
    after = [
      "systemd-pstore.service"
      "alphaplus-pstore-archive.service"
      "dev-disk-by\\x2dpartlabel-pstore.device"
    ];
    serviceConfig = {
      Type = "oneshot";
      RemainAfterExit = true;
      ExecStart = pkgs.writeShellScript "alphaplus-pstore-clear" ''
        set -eu
        dev=/dev/disk/by-partlabel/pstore
        sig="$(${pkgs.coreutils}/bin/dd if="$dev" bs=4 count=1 status=none | ${pkgs.coreutils}/bin/od -An -tx1 | ${pkgs.coreutils}/bin/tr -d ' \n')"
        if [ "$sig" != "00000000" ]; then
          ${pkgs.coreutils}/bin/dd if=/dev/zero of="$dev" bs=4096 count=256 conv=fsync status=none
        fi
      '';
    };
  };

  # Record PMIC PON/PBS reset registers on each boot so intermittent hardware
  # resets can be attributed even after subsequent clean reboots.
  systemd.services.alphaplus-pmic-reset-log = {
    description = "Log PMIC PON and PBS reset status on boot";
    wantedBy = [ "multi-user.target" ];
    after = [ "sys-kernel-debug.mount" "local-fs.target" ];
    unitConfig.ConditionPathIsDirectory = "/sys/kernel/debug/regmap";
    serviceConfig = {
      Type = "oneshot";
      ExecStart = pkgs.writeShellScript "alphaplus-pmic-reset-log" ''
        set -euo pipefail
        dd="${pkgs.coreutils}/bin/dd"
        tr="${pkgs.coreutils}/bin/tr"
        # Each regmap debugfs entry is 9 bytes ("xxxx: yy\n"); seek directly to
        # avoid sequentially reading PM8150B's 0x4800..0x4fff FG SRAM window.
        read_regs() {
          local file="/sys/kernel/debug/regmap/$1/registers"
          local base="$2"
          local cnt="$3"
          [ -r "$file" ] || return 0
          "$dd" if="$file" bs=4096 iflag=skip_bytes,count_bytes \
            skip="$((0x$base * 9))" count="$((cnt * 9))" status=none | "$tr" '\n' ' '
        }

        for sid in 0-00 0-02 0-04; do
          echo "$sid PON(08c0): $(read_regs "$sid" 08c0 16)"
          echo "$sid PBS_PC(7008): $(read_regs "$sid" 7008 8)$(read_regs "$sid" 7031 1)"
          echo "$sid PBS_STS(7090): $(read_regs "$sid" 7090 13)"
          echo "$sid SPMI(0608): $(read_regs "$sid" 0608 9)"
        done
        # PM8150 SPMI master error syndrome registers (0x0708..0x0712) and SDAM3 SPMI/PON records.
        echo "0-00 SPMI_MASTER(0708): $(read_regs 0-00 0708 11)"
        echo "0-00 SDAM3_ERR(b260): $(read_regs 0-00 b260 8)"
        # PM8150B PBUS logger, CLK_DIST, PBS clients, BCL/PD_PHY, ADC_SYNC, and FG/DMA status.
        echo "0-02 BUS/ADC/FG: $(read_regs 0-02 0408 1)$(read_regs 0-02 0443 1)$(read_regs 0-02 0446 1)$(read_regs 0-02 0450 1) $(read_regs 0-02 31e4 1) $(read_regs 0-02 3908 3) $(read_regs 0-02 41bc 1) $(read_regs 0-02 4355 2)$(read_regs 0-02 4370 2)"
        echo "0-02 PBS_CLI/CLK/BCL/PD: $(read_regs 0-02 7108 3)$(read_regs 0-02 7208 3)$(read_regs 0-02 7240 2)$(read_regs 0-02 7246 1) $(read_regs 0-02 5908 1)$(read_regs 0-02 5940 1)$(read_regs 0-02 594a 1) $(read_regs 0-02 1d08 1)$(read_regs 0-02 1d10 1)$(read_regs 0-02 1d18 1)$(read_regs 0-02 1d60 1) $(read_regs 0-02 1710 1)$(read_regs 0-02 1718 1)$(read_regs 0-02 1746 1)"
        # PM8150 SDAM3 retains the last three hardware PON/OFF/FAULT records.
        echo "0-00 PON_HIST(b268): $(read_regs 0-00 b268 24)"
        # Extract reset summary lines from LG XBL/ABL persistent bootlog (0xb02c0000).
        ${pkgs.python3}/bin/python3 - <<'PY' || true
        import mmap, os, re, struct
        base, length = 0xb02c0000, 0x20000
        pat = re.compile(r"PM: PM \d=|PM: (?:HARD|WARM|SMPL|PON|POFF)_|boot 0x.*reason 0x|Reboot_reason:|pon_reason=|PSTORE-BACKUP:")
        try:
            fd = os.open("/dev/mem", os.O_RDONLY | os.O_SYNC)
            try:
                mm = mmap.mmap(fd, length, mmap.MAP_SHARED, mmap.PROT_READ, offset=base)
                try:
                    sig, _cap, wptr = struct.unpack_from("<III", mm, 0)
                    if sig == 0x6c6f6762:
                        end = wptr - base if base + 12 < wptr <= base + length else length
                        # /dev/mem maps no-map DRAM as Device-nGnRnE on arm64; read aligned 32-bit words.
                        words = min((end + 3) // 4, length // 4)
                        buf = struct.pack(f"<{words}I", *struct.unpack_from(f"<{words}I", mm, 0))[12:end]
                        text = buf.decode("ascii", errors="replace")
                        for line in text.splitlines():
                            line = "".join(ch for ch in line if 32 <= ord(ch) < 127).strip()
                            if line and pat.search(line):
                                print("XBL:", line)
                finally:
                    mm.close()
            finally:
                os.close(fd)
        except OSError as exc:
            print("XBL: unavailable:", exc)
        PY
      '';
    };
  };

  hardware.deviceTree = {
    enable = true;
    name = "qcom/sm8150-lg-alphaplus.dtb";
    filter = "sm8150-lg-alphaplus.dtb";
  };

  # Root storage and filesystem drivers are built into the kernel
  boot.initrd.enable = true;
  boot.initrd.systemd.emergencyAccess = true;
  boot.initrd.includeDefaultModules = false;
  boot.initrd.availableKernelModules = lib.mkForce [ ];
  boot.initrd.kernelModules = lib.mkForce [ ];

  boot.loader.grub.enable = false;
  boot.loader.timeout = 0;
  boot.loader.generic-extlinux-compatible = {
    enable = true;
    configurationLimit = 5;
  };
}
