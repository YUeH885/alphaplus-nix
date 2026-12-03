{ config, pkgs, lib, ... }:

let
  dspDir = ../../files/sensors;
  cdspDir = ../../files/cdsp;
  mkPartitionSeedScript = import ./lib-partition-seed.nix { inherit lib pkgs; };

  dspAssets = pkgs.runCommand "alphaplus-dsp-assets" { } ''
    mkdir -p $out/share/qcom/sm8150/LG/alphaplus/dsp/cdsp
    mkdir -p $out/share/qcom/sm8150/LG/alphaplus/dsp/sdsp
    cp -rf ${dspDir}/* $out/share/qcom/sm8150/LG/alphaplus/
    cp -rf ${cdspDir}/* $out/share/qcom/sm8150/LG/alphaplus/dsp/cdsp/
    chmod -R u+w $out
    rm -f $out/share/qcom/sm8150/LG/alphaplus/manifest.json \
          $out/share/qcom/sm8150/LG/alphaplus/dsp/cdsp/manifest.json

    ln -s /var/lib/alphaplus/sensors/registry $out/share/qcom/sm8150/LG/alphaplus/sensors/registry
  '';

  sensorInitScript = mkPartitionSeedScript {
    name = "alphaplus-init-sensor-state";
    partLabel = "sns";
    srcSubdir = "sensors/registry";
    targetDir = "/var/lib/alphaplus/sensors/registry";
    marker = "/var/lib/alphaplus/sensors/.sns-populated";
    mkdirArgs = [ "/var/lib/alphaplus/sensors/registry/registry" ];
    warnOnMountFail = true;
    postHook = ''
      ${pkgs.coreutils}/bin/chown -R fastrpc:fastrpc /var/lib/alphaplus/sensors
      ${pkgs.coreutils}/bin/chmod -R u+rwX,g=rX,o-rwx /var/lib/alphaplus/sensors
      ${pkgs.coreutils}/bin/chmod 0750 /var/lib/alphaplus/sensors /var/lib/alphaplus/sensors/registry
    '';
  };
in
{
  hardware.sensor.iio.enable = true;

  environment.systemPackages = with pkgs; [
    hexagonrpc
    libssc
    dspAssets
  ];

  services.udev.packages = [
    (pkgs.writeTextDir "lib/udev/rules.d/60-hexagonrpcd.rules" ''
      ACTION=="add", SUBSYSTEM=="misc", KERNEL=="fastrpc-*", OWNER="fastrpc", GROUP="fastrpc", MODE="0660"
      SUBSYSTEM=="misc", KERNEL=="fastrpc-cdsp-secure", TAG+="systemd"
    '')
  ];

  users.users.fastrpc = {
    isSystemUser = true;
    group = "fastrpc";
    home = "/run/fastrpc";
    description = "Hexagonrpcd user";
  };
  users.groups.fastrpc = { };

  # FastRPC userspace libraries expect canonical /usr/share/qcom path
  systemd.tmpfiles.rules = [
    "L+ /usr/share/qcom - - - - /run/current-system/sw/share/qcom"
  ];

  systemd.services.hexagonrpcd = {
    description = "Hexagon DSP sensors daemon (LM-G820N)";
    wants = [ "dev-disk-by\\x2dpartlabel-sns.device" ];
    after = [
      "local-fs.target"
      "alphaplus-remoteproc-boot.service"
      "dev-fastrpc\\x2dsdsp.device"
      "dev-disk-by\\x2dpartlabel-sns.device"
    ];
    bindsTo = [ "dev-fastrpc\\x2dsdsp.device" ];
    wantedBy = [ "multi-user.target" ];
    serviceConfig = {
      Type = "notify";
      NotifyAccess = "main";
      User = "fastrpc";
      Group = "fastrpc";
      ExecStartPre = "+${sensorInitScript}";
      ExecStart = "${pkgs.hexagonrpc}/bin/hexagonrpcd -f /dev/fastrpc-sdsp -d sdsp -s -R ${dspAssets}/share/qcom/sm8150/LG/alphaplus";
      StateDirectory = "alphaplus/sensors";
      StateDirectoryMode = "0750";
      ReadWritePaths = [ "/var/lib/alphaplus/sensors" ];
      Restart = "on-failure";
      RestartSec = "2s";
    };
  };

  systemd.services.alphaplus-cdsp-listener = {
    description = "CDSP root protection domain FastRPC listener";
    after = [
      "local-fs.target"
      "dev-fastrpc\\x2dcdsp\\x2dsecure.device"
    ];
    # A transport reset makes the listener exit. Keep its restart job pending
    # until the replacement device is available.
    requires = [ "dev-fastrpc\\x2dcdsp\\x2dsecure.device" ];
    wantedBy = [ "multi-user.target" ];
    serviceConfig = {
      Type = "notify";
      NotifyAccess = "main";
      User = "fastrpc";
      Group = "fastrpc";
      # The old device unit can still be active until udev processes removal.
      ExecStartPre = "${lib.getExe' pkgs.systemd "udevadm"} wait --timeout=10 /dev/fastrpc-cdsp-secure";
      ExecStart = "${pkgs.hexagonrpc}/bin/hexagonrpcd -f /dev/fastrpc-cdsp-secure -d cdsp -R ${dspAssets}/share/qcom/sm8150/LG/alphaplus";
      Restart = "on-failure";
      RestartMode = "direct";
      # Queue the start job immediately so After= orders recovering clients.
      RestartSec = "0";
    };
  };

  systemd.services.iio-sensor-proxy = {
    requires = [ "hexagonrpcd.service" ];
    after = [
      "alphaplus-remoteproc-boot.service"
      "hexagonrpcd.service"
    ];
    wantedBy = [ "hexagonrpcd.service" ];
  };
}
