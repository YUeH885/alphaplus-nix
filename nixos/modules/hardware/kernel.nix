{ config, pkgs, lib, ... }:

{
  boot.kernelPackages = pkgs.linuxPackagesFor pkgs.alphaplus-kernel;

  boot.kernelModules = [
    "uinput"
  ];

  boot.kernelParams = [
    "console=tty0"
    "reboot=w"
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

  # LG ABL copies DRAM 0xb0000000..0xb00fffff to the pstore partition on warm
  # reset and U-Boot restores it before booting Linux; clear the partition
  # once systemd-pstore has archived /sys/fs/pstore so logs are not replayed.
  systemd.services.alphaplus-pstore-clear = {
    description = "Clear archived warm-reset pstore backup partition";
    wantedBy = [ "multi-user.target" ];
    requires = [ "dev-disk-by\\x2dpartlabel-pstore.device" ];
    after = [ "systemd-pstore.service" "dev-disk-by\\x2dpartlabel-pstore.device" ];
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
