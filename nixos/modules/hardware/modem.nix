{ config, pkgs, lib, ... }:

let
  imsd = pkgs.imsd-alphaplus;
  mkPartitionSeedScript = import ./lib-partition-seed.nix { inherit lib pkgs; };
  systemctl = lib.getExe' config.systemd.package "systemctl";

  # ims-pdn-up creates /run/imsd.env at runtime; load it right before exec'ing imsd so
  # systemd's Restart=on-failure retries PDN setup and daemon startup together.
  imsdStartScript = pkgs.writeShellScript "alphaplus-imsd-start" ''
    set -eu
    ${imsd}/libexec/ims-pdn-up
    if [ -r /run/imsd.env ]; then
      while IFS= read -r line || [ -n "$line" ]; do
        case "$line" in
          ""|\#*) continue ;;
          *=*)
            key="''${line%%=*}"
            val="''${line#*=}"
            case "$key" in
              [A-Za-z_][A-Za-z0-9_]*) export "$key=$val" ;;
            esac
            ;;
        esac
      done < /run/imsd.env
    fi
    exec ${lib.getExe imsd}
  '';

  # imsd has no way to learn that the radio was switched on again, so its
  # lifetime follows the ModemManager state instead of a restart-poll loop.
  imsdRadioGateScript = pkgs.writeShellScript "alphaplus-imsd-radio-gate" ''
    set -u
    while :; do
      radio=unknown
      mmcli -m any --monitor-state 2>/dev/null | while IFS= read -r line; do
        state=$(printf '%s\n' "$line" | grep -o "'[a-z-]*'" | tail -n1 | tr -d "'")
        case "$state" in
          disabled) next=off ;;
          locked|enabling|enabled|searching|registered|connecting|connected) next=on ;;
          *) continue ;;
        esac
        [ "$next" = "$radio" ] && continue
        radio=$next
        if [ "$next" = on ]; then
          ${systemctl} start --no-block imsd.service
        else
          ${systemctl} stop --no-block imsd.service
        fi
      done
      sleep 2
    done
  '';

  rprocBootScript = pkgs.writeShellScript "alphaplus-rproc-boot" ''
    for r in /sys/class/remoteproc/remoteproc*; do
      [ -f "$r/state" ] || continue
      [ "$(cat "$r/state")" = offline ] || continue
      echo start > "$r/state" || true
    done
  '';

  populateTqftpReadwrite = mkPartitionSeedScript {
    name = "alphaplus-tqftp-populate";
    partLabel = "persist";
    srcSubdir = "rfs/msm/mpss";
    targetDir = "/var/lib/tqftpserv";
    marker = "/var/lib/tqftpserv/.populated";
    postHook = ''
      ${pkgs.coreutils}/bin/chown -R 0:0 /var/lib/tqftpserv
      ${pkgs.coreutils}/bin/chmod -R u+rwX /var/lib/tqftpserv
    '';
  };

  # Seed writable modem EFS images once from the stock raw partitions so MCFG
  # activation persists across boots without ever writing to physical UFS EFS.
  populateRmtfsReadwrite = pkgs.writeShellScript "alphaplus-rmtfs-populate" ''
    set -eu
    mkdir -p /var/lib/rmtfs
    seed_part() {
      local label="$1"
      local dst="/var/lib/rmtfs/$2"
      local src="/dev/disk/by-partlabel/$label"
      [ -f "$dst" ] && return 0
      ${pkgs.coreutils}/bin/dd if="$src" of="$dst.tmp" bs=65536 status=none
      ${pkgs.coreutils}/bin/chmod 0600 "$dst.tmp"
      ${pkgs.coreutils}/bin/mv -f "$dst.tmp" "$dst"
    }
    seed_part modemst1 modem_fs1
    seed_part modemst2 modem_fs2
    seed_part fsg modem_fsg
    seed_part fsc modem_fsc
    ${pkgs.coreutils}/bin/sync /var/lib/rmtfs
  '';
in
{
  networking.modemmanager = {
    enable = true;
    package = pkgs.modemmanager-alphaplus;
  };

  systemd.services.ModemManager = {
    wantedBy = [ "multi-user.target" ];
    after = [ "rmtfs.service" "alphaplus-remoteproc-boot.service" "alphaplus-vss-init.service" ];
    # The integrated modem keeps the IMS bearer up while the AP sleeps.
    serviceConfig.ExecStart = [
      ""
      "${config.networking.modemmanager.package}/sbin/ModemManager --test-quick-suspend-resume"
    ];
  };

  services.dbus.packages = [ imsd ];

  systemd.services.imsd = {
    description = "Userspace IMS and VoLTE";
    requires = [ "ModemManager.service" ];
    partOf = [ "ModemManager.service" ];
    after = [ "ModemManager.service" "network.target" ];
    path = with pkgs; [
      coreutils gawk gnugrep gnused iproute2 libqmi
      modemmanager-alphaplus nftables pipewire util-linux
    ];
    environment = {
      IMSD_PCSCF = lib.getExe' imsd "imsd-pcscf";
      IMSD_MEDIA = lib.getExe' imsd "imsd-media";
      SMS_OVER_IMS = "1";
      LC_ALL = "C";
    };
    serviceConfig = {
      Type = "simple";
      EnvironmentFile = "-/etc/imsd.env";
      ExecStart = "${imsdStartScript}";
      StateDirectory = "imsd";
      StateDirectoryMode = "0700";
      Restart = "on-failure";
      RestartSec = 5;
      RestartSteps = 5;
      RestartMaxDelaySec = 120;
      KillMode = "mixed";
      TimeoutStopSec = 10;
    };
  };

  systemd.services.imsd-radio-gate = {
    description = "Run imsd only while the modem radio is enabled";
    requires = [ "ModemManager.service" ];
    partOf = [ "ModemManager.service" ];
    after = [ "ModemManager.service" ];
    wantedBy = [ "multi-user.target" "ModemManager.service" ];
    path = with pkgs; [ coreutils gnugrep modemmanager-alphaplus ];
    environment.LC_ALL = "C";
    serviceConfig = {
      ExecStart = "${imsdRadioGateScript}";
      Restart = "always";
      RestartSec = 5;
    };
  };

  systemd.services.alphaplus-vss-init = {
    description = "LG vss_common QRTR handshake for modem SIM readiness";
    after = [ "local-fs.target" ];
    before = [ "alphaplus-remoteproc-boot.service" "ModemManager.service" ];
    wantedBy = [ "multi-user.target" ];
    serviceConfig = {
      ExecStart = lib.getExe pkgs.alphaplus-vss-init;
      Restart = "always";
      RestartSec = "1s";
    };
  };

  environment.systemPackages = with pkgs; [
    imsd
    rmtfs
    tqftpserv
    qbootctl
    qrtr
  ];

  systemd.services.alphaplus-remoteproc-boot = {
    description = "Boot offline Qualcomm remote processors from rootfs firmware";
    requires = [ "tqftpserv.service" "rmtfs.service" ];
    after = [ "local-fs.target" "tqftpserv.service" "rmtfs.service" ];
    wantedBy = [ "multi-user.target" ];
    serviceConfig = {
      Type = "oneshot";
      RemainAfterExit = true;
      ExecStart = "${rprocBootScript}";
    };
  };

  systemd.services.rmtfs = {
    description = "Qualcomm Remote Filesystem Service (RMTFS)";
    requires = [
      "tqftpserv.service"
      "dev-disk-by\\x2dpartlabel-modemst1.device"
      "dev-disk-by\\x2dpartlabel-modemst2.device"
      "dev-disk-by\\x2dpartlabel-fsg.device"
      "dev-disk-by\\x2dpartlabel-fsc.device"
    ];
    after = [
      "local-fs.target"
      "tqftpserv.service"
      "dev-disk-by\\x2dpartlabel-modemst1.device"
      "dev-disk-by\\x2dpartlabel-modemst2.device"
      "dev-disk-by\\x2dpartlabel-fsg.device"
      "dev-disk-by\\x2dpartlabel-fsc.device"
    ];
    wantedBy = [ "multi-user.target" ];
    serviceConfig = {
      StateDirectory = "rmtfs";
      StateDirectoryMode = "0700";
      ExecStartPre = "${populateRmtfsReadwrite}";
      ExecStart = "${pkgs.rmtfs}/bin/rmtfs -o /var/lib/rmtfs -s";
      Restart = "always";
      RestartSec = "1s";
      TimeoutStopSec = 10;
    };
  };

  systemd.services.tqftpserv = {
    description = "Qualcomm TFTP firmware server";
    requires = [ "dev-disk-by\\x2dpartlabel-persist.device" ];
    after = [ "local-fs.target" "dev-disk-by\\x2dpartlabel-persist.device" ];
    wantedBy = [ "multi-user.target" ];
    serviceConfig = {
      StateDirectory = "tqftpserv";
      StateDirectoryMode = "0700";
      ExecStartPre = "${populateTqftpReadwrite}";
      ExecStart = "${pkgs.tqftpserv}/bin/tqftpserv";
      Restart = "always";
      RestartSec = "1s";
      TimeoutStopSec = 10;
    };
  };

  systemd.services.qbootctl = {
    description = "Mark boot successful for Qualcomm ABL";
    requires = [ "dev-disk-by\\x2dpartlabel-boot_a.device" "dev-disk-by\\x2dpartlabel-boot_b.device" ];
    after = [ "dev-disk-by\\x2dpartlabel-boot_a.device" "dev-disk-by\\x2dpartlabel-boot_b.device" ];
    wantedBy = [ "multi-user.target" ];
    serviceConfig = {
      Type = "oneshot";
      RemainAfterExit = true;
      ExecStart = "${pkgs.qbootctl}/bin/qbootctl -m";
    };
  };
}
