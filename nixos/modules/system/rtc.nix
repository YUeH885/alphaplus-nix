{ pkgs, ... }:

let
  rtcCounter = "/sys/class/rtc/rtc0/since_epoch";
  syncStamp = "/run/systemd/timesync/synchronized";
  date = "${pkgs.coreutils}/bin/date";
  clock = pkgs.writeShellScript "alphaplus-rtc-clock" ''
    set -eu

    reference="$STATE_DIRECTORY/reference"
    read -r rtc < ${rtcCounter}

    case "$1" in
      restore)
        [ -f "$reference" ] || exit 0
        read -r saved_rtc saved_utc < "$reference"
        # A reset PMIC counter cannot account for elapsed time.
        (( rtc >= saved_rtc )) || exit 0
        restored=$((saved_utc + rtc - saved_rtc))
        (( restored > $(${date} +%s) )) || exit 0
        restored_time=$(${date} -u --set "@$restored" --iso-8601=seconds)
        printf 'Restored system time from RTC: %s\n' "$restored_time"
        ;;
      save)
        utc=$(${date} +%s)
        printf '%s %s\n' "$rtc" "$utc" > "$reference.new"
        ${pkgs.coreutils}/bin/mv -T "$reference.new" "$reference"
        ;;
    esac
  '';
  state = {
    Type = "oneshot";
    StateDirectory = "alphaplus-rtc";
    StateDirectoryMode = "0700";
  };
in
{
  systemd.services.alphaplus-rtc-restore = {
    description = "Restore system time from the AlphaPlus RTC";
    wantedBy = [ "sysinit.target" ];
    after = [ "local-fs.target" ];
    before = [ "sysinit.target" "time-set.target" "systemd-timesyncd.service" "shutdown.target" ];
    conflicts = [ "shutdown.target" ];
    unitConfig = {
      DefaultDependencies = false;
      ConditionPathExists = rtcCounter;
    };
    serviceConfig = state // {
      ExecStart = "${clock} restore";
    };
  };

  systemd.paths.alphaplus-rtc-save = {
    description = "Watch for systemd-timesyncd clock updates";
    wantedBy = [ "sysinit.target" ];
    before = [ "sysinit.target" "systemd-timesyncd.service" "shutdown.target" ];
    conflicts = [ "shutdown.target" ];
    unitConfig.DefaultDependencies = false;
    pathConfig.PathChanged = syncStamp;
  };

  systemd.services.alphaplus-rtc-save = {
    description = "Save the AlphaPlus RTC reference time";
    wantedBy = [ "multi-user.target" ];
    unitConfig.ConditionPathExists = [ rtcCounter syncStamp ];
    serviceConfig = state // {
      ExecStart = "${clock} save";
    };
  };
}
