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

  # Avoid frequent runtime power-rail cycling by blocking runtime cluster
  # collapse (9825 us) while still allowing per-CPU power collapse (1264 us)
  # and s2idle sleep.
  systemd.tmpfiles.settings.alphaplus-cpu0-qos = {
    "/sys/devices/system/cpu/cpu0/power/pm_qos_resume_latency_us".w.argument = "2000";
  };

  systemd.services.systemd-suspend.serviceConfig = {
    ExecStart = [ "" "${suspend}" ];
    TimeoutStartSec = "infinity";
  };
}
