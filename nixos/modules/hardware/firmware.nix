{ config, pkgs, lib, ... }:

let
  firmwareDir = ../../files/firmware;
  dspFirmware = lib.fileset.toSource {
    root = firmwareDir;
    fileset = lib.fileset.fileFilter (
      file: lib.any (prefix: lib.hasPrefix prefix file.name) [ "adsp." "cdsp." "slpi." ]
    ) firmwareDir;
  };
  earlyFirmware = pkgs.runCommand "alphaplus-early-firmware" { } ''
    mkdir -p "$out"
    cp ${dspFirmware}/* "$out/"
    cp ${pkgs.wireless-regdb}/lib/firmware/regulatory.db{,.p7s} "$out/"
  '';
  firmwarePkg = pkgs.runCommand "alphaplus-firmware" { } ''
    mkdir -p $out/lib/firmware
    cp -r --no-preserve=mode ${firmwareDir}/* $out/lib/firmware/
    rm -f $out/lib/firmware/manifest.json
    install -Dm644 ${pkgs.linux-firmware}/lib/firmware/ath10k/WCN3990/hw1.0/firmware-5.bin \
      $out/lib/firmware/ath10k/WCN3990/hw1.0/firmware-5.bin
    ln -sfn /run/alphaplus/firmware/ath10k/WCN3990/hw1.0/wlan_mac.bin \
      $out/lib/firmware/ath10k/WCN3990/hw1.0/wlan_mac.bin
  '';
in
{
  hardware.enableRedistributableFirmware = false;
  hardware.enableAllFirmware = false;
  nixpkgs.config.allowUnfree = true;

  # Userspace daemons and kernel loader require uncompressed raw firmware files
  hardware.firmwareCompression = "none";

  # Built-in firmware consumers probe before the root filesystem is mounted.
  boot.initrd.systemd.contents."/etc/firmware".source = "${earlyFirmware}";
  boot.kernelParams = [ "firmware_class.path=/etc/firmware" ];

  # Compatibility link for services expecting traditional firmware location
  systemd.tmpfiles.rules = [
    "L+ /lib/firmware - - - - /run/current-system/firmware"
  ];

  hardware.firmware = [ firmwarePkg pkgs.wireless-regdb ];
}
