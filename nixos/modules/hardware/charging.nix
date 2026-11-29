{ lib, pkgs, ... }:

let
  batteryDevice = "sys-subsystem-power_supply-devices-battery.device";
  helper = "${pkgs.alphaplus-bypass-charging}/libexec/alphaplus-charge-control";
in
{
  # Replace the PowerDevil charge helper's activation entry in the system profile.
  environment.systemPackages = [ (lib.hiPrio pkgs.alphaplus-bypass-charging) ];

  services.udev.extraRules = ''
    SUBSYSTEM=="power_supply", KERNEL=="battery", TAG+="systemd", ENV{SYSTEMD_ALIAS}+="/sys/subsystem/power_supply/devices/battery"
  '';

  systemd.services.alphaplus-charge-restore = {
    description = "Restore AlphaPlus battery charge settings";
    wantedBy = [ "multi-user.target" ];
    requires = [ batteryDevice ];
    after = [ batteryDevice ];
    before = [ "upower.service" "display-manager.service" ];
    serviceConfig = {
      Type = "oneshot";
      RemainAfterExit = true;
      StateDirectory = "alphaplus-charge-control";
      StateDirectoryMode = "0700";
      ExecStart = "${helper} --restore";
    };
  };

  systemd.services.alphaplus-charge-helper = {
    description = "AlphaPlus battery charge settings helper";
    wants = [ "alphaplus-charge-restore.service" ];
    after = [ "alphaplus-charge-restore.service" ];
    serviceConfig = {
      Type = "dbus";
      BusName = "org.kde.powerdevil.chargethresholdhelper";
      ExecStart = helper;
    };
  };

  security.polkit.extraConfig = ''
    polkit.addRule(function(action, subject) {
      if (action.id == "org.kde.powerdevil.chargethresholdhelper.setbypasscharging"
          && subject.local && subject.active && subject.isInGroup("wheel")) {
        return polkit.Result.YES;
      }
    });
  '';
}
