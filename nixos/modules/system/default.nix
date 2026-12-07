{ config, pkgs, lib, ... }:

let
  # The GICv3 driver picks one online CPU from each mask. Package-wide
  # affinity therefore sends these IRQs to CPU0 on AlphaPlus.
  # Ban IRQs whose kernel smp_affinity is read-only (0444); check mode rather
  # than `[ -w ]` because irqbalance runs as root.
  irqbalancePolicy = pkgs.writeShellScript "alphaplus-irqbalance-policy" ''
    affinity="/proc/irq/$2/smp_affinity"
    # Keep qcom_wdt bark on CPU0 so a wedged secondary core cannot suppress watchdog panics.
    if [ -e "/proc/irq/$2/wdt_bark" ]; then
      printf '%s\n' 'ban=true'
    elif [ -f "$affinity" ] && [ "$(${pkgs.coreutils}/bin/stat -c %a "$affinity")" = 644 ]; then
      printf '%s\n' 'balance_level=core'
    else
      printf '%s\n' 'ban=true'
    fi
  '';
in
{
  imports = [
    ./boot.nix
    ./users.nix
    ./network.nix
    ./rtc.nix
  ];

  time.timeZone = "Asia/Shanghai";
  i18n.defaultLocale = "zh_CN.UTF-8";

  documentation.nixos.enable = false;

  systemd.settings.Manager = {
    LogTarget = "journal";
    ShowStatus = false;
    # qcom_wdt max_timeout on SM8150 sleep_clk is 31s.
    RuntimeWatchdogSec = "30s";
    RebootWatchdogSec = "30s";
  };
  services.journald.settings.Journal = {
    SystemMaxUse = "200M";
  };
  services.irqbalance.enable = true;
  systemd.services.irqbalance = {
    environment.IRQBALANCE_BANNED_CPULIST = "4-7";
    serviceConfig.ExecStart = [
      ""
      "${lib.getExe config.services.irqbalance.package} --journal --policyscript=${irqbalancePolicy}"
    ];
  };
  boot.kernel.sysctl = {
    "kernel.hardlockup_all_cpu_backtrace" = 1;
    "kernel.softlockup_all_cpu_backtrace" = 1;
    "kernel.watchdog_thresh" = 15;
    "vm.dirty_expire_centisecs" = 500;
    "vm.stat_interval" = 10;
    "vm.swappiness" = 180;
    "vm.watermark_boost_factor" = 0;
    "vm.watermark_scale_factor" = 125;
    "vm.page-cluster" = 0;
  };
  zramSwap = {
    enable = true;
    algorithm = "zstd";
    memoryPercent = 100;
    priority = 100;
  };

  nix.channel.enable = false;

  nix.settings = {
    experimental-features = [ "nix-command" "flakes" ];
    auto-optimise-store = true;
    nix-path = config.nix.nixPath;
    extra-substituters = [ "https://alphaplus-nix.hwrng.dev" ];
    extra-trusted-public-keys = [
      "alphaplus-cache-1:vEKvOaAhSomjA2SE/+8LgiNcai6j+fl8YvKeOUwIB8M="
    ];
  };

  nix.gc = {
    automatic = true;
    dates = "weekly";
    options = "--delete-older-than 14d";
  };

  system.stateVersion = "24.11";
}
