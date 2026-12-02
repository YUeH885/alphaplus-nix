{ config, pkgs, lib, ... }:

let
  wireplumberConf = ../../files/wireplumber/wireplumber.conf.d;
  wireplumberScripts = ../../files/wireplumber/scripts;
  acpProfileSets = ../../files/alsa-card-profile/mixer/profile-sets;
  acpPaths = ../../files/alsa-card-profile/mixer/paths;

  wireplumberConfigs = pkgs.runCommand "alphaplus-wireplumber-configs" { } ''
    mkdir -p $out/share/wireplumber/wireplumber.conf.d
    mkdir -p $out/share/wireplumber/scripts
    cp ${wireplumberConf}/*.conf $out/share/wireplumber/wireplumber.conf.d/
    cp -r ${wireplumberScripts}/* $out/share/wireplumber/scripts/
  '';

  alsaCardProfiles = pkgs.runCommand "alphaplus-alsa-card-profiles" { } ''
    mkdir -p $out/share/alsa-card-profile/mixer/profile-sets
    mkdir -p $out/share/alsa-card-profile/mixer/paths
    cp ${acpProfileSets}/* $out/share/alsa-card-profile/mixer/profile-sets/
    cp ${acpPaths}/* $out/share/alsa-card-profile/mixer/paths/
  '';

  audioEnv = {
    ACP_PROFILES_DIR = "${alsaCardProfiles}/share/alsa-card-profile/mixer/profile-sets";
    ACP_PATHS_DIR = "${alsaCardProfiles}/share/alsa-card-profile/mixer/paths";
    SPA_PLUGIN_DIR = "${pkgs.pipewire-spa-alphaplus}/lib/spa-0.2:${pkgs.pipewire}/lib/spa-0.2";
  };
in
{
  security.rtkit.enable = true;
  # PipeWire/WirePlumber ACP owns desktop routing and software volume state;
  # run alsactl init on card arrival so 00-alphaplus.conf configures capture
  # without alsactl store failing on the volatile TFA9872 DSP Resistance control.
  services.udev.extraRules = ''
    ACTION=="add", SUBSYSTEM=="sound", KERNEL=="controlC*", KERNELS!="card*", RUN+="${pkgs.alsa-utils}/bin/alsactl init $attr{device/number}"
  '';
  services.pipewire = {
    enable = true;
    alsa.enable = true;
    alsa.support32Bit = false;
    pulse.enable = true;
    wireplumber = {
      enable = true;
      configPackages = [ wireplumberConfigs ];
    };

    extraConfig.pipewire."10-alphaplus-hires" = {
      "context.properties" = {
        "default.clock.rate" = 48000;
        "default.clock.allowed-rates" = [ 44100 48000 88200 96000 176400 192000 ];
      };
    };
  };

  environment.sessionVariables = audioEnv;
  systemd.user.services.pipewire.environment = audioEnv;
  systemd.user.services.wireplumber.environment = audioEnv // {
    LC_ALL = "C.UTF-8";
    LANGUAGE = "en";
  };
  systemd.user.services.pipewire-pulse.environment = {
    LC_ALL = "C.UTF-8";
    LANGUAGE = "en";
  };

  environment.systemPackages = [ pkgs.alsa-utils ];

  systemd.services.alphaplus-call-audio = {
    description = "LG alphaplus modem call audio";
    after = [ "ModemManager.service" ];
    wantedBy = [ "multi-user.target" ];
    serviceConfig = {
      ExecStart = lib.getExe pkgs.alphaplus-call-audio;
      Restart = "on-failure";
      RestartSec = "1s";
    };
  };

  environment.etc."alsa/conf.d/51-alphaplus.conf".source =
    ../../files/alsa/51-alphaplus.conf;
}
