{
  config,
  lib,
  pkgs,
  ...
}:

let
  cfg = config.alphaplus.hardware.face3d;
  qsee = pkgs.qsee-supplicant;
  face3d = pkgs.alphaplus-face3d;
  face3dManifest = builtins.fromJSON (builtins.readFile ../../files/face3d/manifest.json);
  face3dChecksums = lib.concatStringsSep "\n" (
    lib.mapAttrsToList (name: hash: "${hash}  ${name}") face3dManifest
  );
  assets = pkgs.runCommand "alphaplus-face3d-assets" { } ''
    cd ${../../files/face3d}
    sha256sum -c <<'EOF'
    ${face3dChecksums}
    EOF
    install -Dm644 LibFFE.fr3d "$out/LibFFE.fr3d"
    install -Dm644 -t "$out/dsp/cdsp" libface_proxy_skel.so libdspCV_skel.so libapps_mem_heap.so
  '';
  calibration = "/run/alphaplus-face3d/tof/pmd.spc";
  factoryPartition = "/dev/disk/by-partlabel/drm";
  factoryDevice = "dev-disk-by\\x2dpartlabel-drm.device";
  cdsp = "alphaplus-cdsp-listener.service";
  qseeListener = "alphaplus-qsee-supplicant.service";
  apps = map (app: "alphaplus-qsee-${app}.service") [
    "seccam64"
    "faceid64"
  ];
  client = pkgs.writeShellScript "alphaplus-face3d-client" ''
    exec ${face3d}/bin/face3d-client ${assets}/LibFFE.fr3d ${calibration}
  '';
  runClient = pkgs.writeShellScript "alphaplus-face3d" ''
    set -eu
    ${lib.getExe' pkgs.util-linux "mount"} -t ext4 -o ro,noload,nosuid,nodev,noexec \
      ${factoryPartition} /run/alphaplus-face3d

    exec ${pkgs.hexagonrpc}/bin/hexagonrpcd -f /dev/fastrpc-cdsp-secure -d cdsp \
      -c /usr/share/qcom/sm8150/LG/alphaplus/dsp/cdsp/fastrpc_shell_3 \
      -R ${assets} -p ${client}
  '';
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
        after = [ "dev-teepriv0.device" ];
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
        description = "LG Face3D CDSP initialization";
        wantedBy = [ "multi-user.target" ];
        wants = [ factoryDevice ];
        after = [ cdsp factoryDevice ] ++ apps;
        requires = [ cdsp ] ++ apps;

        unitConfig.ConditionPathExists = factoryPartition;
        serviceConfig = {
          ExecStart = runClient;
          KillMode = "mixed";
          Restart = "on-failure";
          RestartSec = "2s";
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
