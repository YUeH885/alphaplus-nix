{ config, lib, pkgs, ... }:

let
  inherit (pkgs.kdePackages) kwin libkscreen plasma-desktop plasma-keyboard;
  kscreenDoctor = lib.getExe' libkscreen "kscreen-doctor";
  theme = pkgs.runCommand "alphaplus-sddm-theme" {
    nativeBuildInputs = [ pkgs.buildPackages.python3 ];
  } ''
    mkdir -p "$out/share/sddm/themes"
    python3 ${../../files/desktop/sddm/configure-sddm-theme.py} \
      "${plasma-desktop}/share/sddm/themes/breeze" \
      "$out/share/sddm/themes/breeze-alphaplus"
  '';
  idleScript = pkgs.runCommand "alphaplus-sddm-idle" { } ''
    install -Dm755 ${../../files/desktop/sddm/sddm-idle.sh} "$out"
    substituteInPlace "$out" \
      --replace-fail "#!/bin/sh" "#!${pkgs.runtimeShell}" \
      --replace-fail "/usr/bin/swayidle" "${lib.getExe pkgs.swayidle}" \
      --replace-fail "/usr/bin/kscreen-doctor" "${kscreenDoctor}"
  '';
  greeterConfig = ../../files/desktop/kwinoutputconfig.json;
  greeterState = pkgs.writeText "alphaplus-sddm-state.conf" ''
    [Last]
    User=alphaplus
  '';
  prepareGreeter = pkgs.runCommand "alphaplus-prepare-greeter-sleep" { } ''
    install -Dm755 ${../../files/desktop/sddm/prepare-greeter-sleep.py} "$out"
    substituteInPlace "$out" \
      --replace-fail "#!/usr/bin/python3" "#!${lib.getExe pkgs.python3}" \
      --replace-fail "/usr/bin/kscreen-doctor" "${kscreenDoctor}" \
      --replace-fail "@loginctl@" "${lib.getExe' config.systemd.package "loginctl"}"
  '';
in
{
  environment.systemPackages = [ theme ];

  services.displayManager.sddm = {
    enable = true;
    theme = "breeze-alphaplus";
    settings.Theme = {
      CursorTheme = "breeze_cursors";
      CursorSize = 24;
    };
    wayland = {
      enable = true;
      compositor = "kwin";
      compositorCommand = lib.concatStringsSep " " [
        (lib.getExe' kwin "kwin_wayland")
        "--no-global-shortcuts --no-kactivities --no-lockscreen --locale1"
        "--inputmethod ${lib.getExe' plasma-keyboard "plasma-keyboard"}"
        "${idleScript}"
      ];
    };
  };

  users.users.sddm.extraGroups = [ "video" ];

  # Reset the greeter output config on boot/switch so power loss or KWin fallback rewrites cannot
  # stick across boots (`C+` skips existing regular files in systemd-tmpfiles).
  systemd.tmpfiles.rules = [
    "d /var/lib/sddm/.config 0755 sddm sddm -"
    "r /var/lib/sddm/.config/kwinoutputconfig.json - - - -"
    "C /var/lib/sddm/.config/kwinoutputconfig.json 0644 sddm sddm - ${greeterConfig}"
    "C /var/lib/sddm/state.conf 0644 sddm sddm - ${greeterState}"
  ];

  systemd.services.systemd-suspend.serviceConfig.ExecStartPre = [ "${prepareGreeter}" ];
}
