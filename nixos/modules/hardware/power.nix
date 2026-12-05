{ config, lib, pkgs, ... }:

let
  suspend = pkgs.runCommand "alphaplus-suspend" { } ''
    install -Dm755 ${../../files/hardware/suspend-maintenance.py} "$out"
    substituteInPlace "$out" \
      --replace-fail "#!/usr/bin/python3" "#!${lib.getExe pkgs.python3}" \
      --replace-fail "/usr/lib/systemd/systemd-sleep" "${config.systemd.package}/lib/systemd/systemd-sleep" \
      --replace-fail "@usb_sleep_policy@" "${lib.getExe pkgs.alphaplus-usb-sleep-policy}" \
      --replace-fail "@busctl@" "${lib.getExe' config.systemd.package "busctl"}"
  '';
in
{
  services.logind.settings.Login = {
    HandlePowerKey = "ignore";
    HandlePowerKeyLongPress = "ignore";
  };

  systemd.sleep.settings.Sleep.SuspendState = "mem";

  systemd.services.systemd-suspend.serviceConfig = {
    ExecStart = [ "" "${suspend}" ];
    TimeoutStartSec = "infinity";
  };
}
