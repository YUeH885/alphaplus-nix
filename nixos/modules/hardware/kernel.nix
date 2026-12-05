{ config, pkgs, lib, ... }:

{
  boot.kernelPackages = pkgs.linuxPackagesFor pkgs.alphaplus-kernel;

  boot.kernelModules = [
    "uinput"
  ];

  boot.kernelParams = [
    "console=tty0"
  ];

  # CONFIG_MAGIC_SYSRQ and CONFIG_COMPAT are disabled in alphaplus-kernel.config;
  # prefixing with "-" overrides systemd/NixOS defaults to ignore ENOENT.
  boot.kernel.sysctl = {
    "-kernel.sysrq" = 16;
    "-vm.mmap_rnd_compat_bits" = 16;
  };

  boot.extraModprobeConfig = builtins.readFile ../../files/modprobe/alphaplus-pstore.conf;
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

  # The backend exposes previous-boot records after the usual sysinit archive step.
  systemd.services.systemd-pstore.enable = false;
  systemd.services.alphaplus-pstore-blk = {
    description = "Load and archive persistent kernel logs";
    wantedBy = [ "multi-user.target" ];
    requires = [ "dev-disk-by\\x2dpartlabel-pstore.device" ];
    after = [ "dev-disk-by\\x2dpartlabel-pstore.device" ];
    unitConfig.RequiresMountsFor = [ "/sys/fs/pstore" "/var/lib/systemd/pstore" ];
    serviceConfig = {
      Type = "oneshot";
      ExecStart = "${pkgs.kmod}/bin/modprobe pstore_blk";
      ExecStartPost = "${config.systemd.package}/lib/systemd/systemd-pstore";
      RemainAfterExit = true;
      StateDirectory = "systemd/pstore";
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
