{ config, pkgs, lib, ... }:

let
  udevRules = pkgs.runCommand "alphaplus-udev-rules" { } ''
    mkdir -p "$out/lib/udev/rules.d"
    cp ${../../files/udev/rules.d}/*.rules "$out/lib/udev/rules.d/"
    substituteInPlace "$out/lib/udev/rules.d/70-alphaplus-camera.rules" \
      --replace-fail '/bin/chmod' '${pkgs.coreutils}/bin/chmod'
  '';

  feedbackdTheme = pkgs.runCommand "alphaplus-feedbackd-theme" { } ''
    install -Dm644 "${../../files/feedbackd/themes}/lg,alphaplus.json" \
      "$out/share/feedbackd/themes/lg,alphaplus.json"
  '';
in
{
  imports = [
    ./kernel.nix
    ./firmware.nix
    ./face3d.nix
    ./modem.nix
    ./audio.nix
    ./sensors.nix
    ./wifi.nix
    ./bluetooth.nix
    ./gnss.nix
    ./nfc.nix
    ./camera.nix
    ./charging.nix
    ./power.nix
    ./usb.nix
  ];

  environment.systemPackages = [ pkgs.feedbackd feedbackdTheme pkgs.libqmi pkgs.iw ];
  environment.variables.GST_VA_ALL_DRIVERS = "1";
  hardware.graphics.extraPackages = [
    (lib.hiPrio pkgs.turnip-alphaplus)
    pkgs.qcom-va-driver
  ];
  services.dbus.packages = [ pkgs.feedbackd ];
  systemd.packages = [ pkgs.feedbackd ];
  # Preserve numeric 70-/72- rule ordering ahead of systemd 73-seat-late.rules for uaccess ACLs.
  services.udev.packages = [ pkgs.feedbackd udevRules ];
  services.udev.extraRules = ''
    ACTION=="add|bind", SUBSYSTEM=="mipi-dsi", DRIVER=="panel-lg-sw43410", TEST=="sunlight_enhancement", RUN+="${pkgs.coreutils}/bin/chgrp video /sys%p/sunlight_enhancement", RUN+="${pkgs.coreutils}/bin/chmod g+w /sys%p/sunlight_enhancement"
  '';

  users.groups.feedbackd = { };

  systemd.tmpfiles.rules = [
    "d /var/lib/alphaplus/display 2775 root video -"
    "L+ /usr/share/feedbackd - - - - /run/current-system/sw/share/feedbackd"
  ];
}
