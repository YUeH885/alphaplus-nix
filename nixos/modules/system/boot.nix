{ config, pkgs, lib, ... }:

{
  fileSystems."/" = {
    device = "/dev/disk/by-partlabel/linux";
    fsType = "f2fs";
    options = [
      "rw"
      "noatime"
      "compress_algorithm=zstd"
      "compress_chksum"
      "compress_extension=*"
      "data_flush"
      "fsync_mode=strict"
      "atgc"
      "gc_merge"
      "lazytime"
      "checkpoint_merge"
      "errors=remount-ro"
    ];
  };

  # Flush dirty data after NixOS activation rewrites /etc and /var/lib/nixos via
  # rename() without fsync(); F2FS lacks ext4's auto_da_alloc protection.
  system.activationScripts.alphaplus-sync-etc = {
    deps = [ "users" "etc" ];
    text = ''
      ${pkgs.coreutils}/bin/sync -f /etc /var/lib/nixos
    '';
  };

  systemd.tmpfiles.rules = [
    "w /sys/fs/f2fs/*/cp_interval - - - - 20"
  ];
  # F2FS does not support Btrfs NOCOW (+C), which triggers tmpfiles errors on /var/log/journal.
  environment.etc."tmpfiles.d/journal-nocow.conf".source = "/dev/null";

  fileSystems."/boot" = {
    device = "/dev/disk/by-partlabel/product_a";
    fsType = "ext4";
    options = [ "rw" "noatime" ];
  };

  fileSystems."/sys/fs/pstore" = {
    device = "pstore";
    fsType = "pstore";
    options = [ "nosuid" "nodev" "noexec" ];
  };
}
