{
  config,
  lib,
  pkgs,
  ...
}:

let
  cfg = config.alphaplus.hardware.face3d;
  qsee = pkgs.qsee-supplicant;
  hal = pkgs.alphaplus-face3d-android;
  cdsp = "alphaplus-cdsp-listener.service";
  qseeListener = "alphaplus-qsee-supplicant.service";
  apps = map (app: "alphaplus-qsee-${app}.service") [
    "seccam64"
    "faceid64"
  ];
  partDevices = [
    "dev-disk-by\\x2dpartlabel-vendor_b.device"
    "dev-disk-by\\x2dpartlabel-system_b.device"
    "dev-disk-by\\x2dpartlabel-drm.device"
  ];

  client = pkgs.writeShellScript "alphaplus-face3d-client" ''
    set -eu
    exec ${pkgs.coreutils}/bin/env -i HEXAGONRPC_FD="$HEXAGONRPC_FD" \
      LD_LIBRARY_PATH=/shim/lib:/vendor/lib64:/apex/com.android.vndk.v30/lib64:/system/lib64:/apex/com.android.runtime/lib64/bionic \
      ${pkgs.coreutils}/bin/chroot /run/alphaplus-face3d/root /shim/bin/face3d-hal
  '';
  runHal = pkgs.writeShellScript "alphaplus-face3d" (
    builtins.replaceStrings [ "@android@" "@client@" ] [ "${hal}" "${client}" ] (
      builtins.readFile ../../pkgs/alphaplus-face3d/run.sh
    )
  );
  startApp = name: dependencies: {
    description = "LG Face3D secure application ${name}";
    after = [ qseeListener ] ++ dependencies;
    requires = [ qseeListener ] ++ dependencies;
    partOf = [ "alphaplus-face3d.service" ];

    serviceConfig = {
      Type = "notify";
      ExecStart = "${qsee}/bin/qsee-app-loader ${name}";
      TimeoutStartSec = "30s";
      ProtectSystem = "strict";
      ProtectHome = true;
      NoNewPrivileges = true;
    };
  };
in
{
  options.alphaplus.hardware.face3d.enable =
    lib.mkEnableOption "the LG Face3D initialization service required by the CDSP"
    // {
      default = true;
    };

  config = lib.mkIf cfg.enable {
    services.udev.packages = [
      (pkgs.writeTextDir "lib/udev/rules.d/60-alphaplus-qseecom.rules" ''
        SUBSYSTEM=="tee", KERNEL=="teepriv0", TAG+="systemd"
      '')
    ];

    systemd.services = {
      alphaplus-qsee-supplicant = {
        description = "Qualcomm QSEECom userspace listeners";
        after = [
          cdsp
          "dev-teepriv0.device"
        ];
        requires = [ cdsp ];
        bindsTo = [ "dev-teepriv0.device" ];
        partOf = [ "alphaplus-face3d.service" ];
        serviceConfig = {
          Type = "notify";
          ExecStart = "${qsee}/bin/qsee-supplicant --state-dir /var/lib/alphaplus-qsee";
          StateDirectory = "alphaplus-qsee";
          StateDirectoryMode = "0700";
          TimeoutStartSec = "20s";
          ProtectSystem = "strict";
          ProtectHome = true;
          NoNewPrivileges = true;
          PrivateTmp = true;
        };
      };

      alphaplus-qsee-seccam64 = startApp "seccam64" [ ];
      alphaplus-qsee-faceid64 = startApp "faceid64" [ "alphaplus-qsee-seccam64.service" ];

      alphaplus-face3d = {
        description = "LG stock Face3D HAL";
        wantedBy = [ "multi-user.target" ];
        wants = partDevices;
        after = [ cdsp ] ++ apps ++ partDevices;
        requires = [ cdsp ] ++ apps;
        path = [
          pkgs.coreutils
          pkgs.hexagonrpc
          pkgs.util-linux
        ];

        unitConfig.ConditionPathExists = [
          "/dev/disk/by-partlabel/vendor_b"
          "/dev/disk/by-partlabel/system_b"
          "/dev/disk/by-partlabel/drm"
        ];
        serviceConfig = {
          ExecStart = runHal;
          RuntimeDirectory = "alphaplus-face3d";
          RuntimeDirectoryMode = "0700";
          PrivateMounts = true;
          ProtectHome = true;
          NoNewPrivileges = true;
          RestrictAddressFamilies = [ "AF_UNIX" ];
          LimitCORE = 0;
        };
      };
    };
  };
}
