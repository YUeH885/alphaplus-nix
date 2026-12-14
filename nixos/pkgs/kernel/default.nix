{ buildPackages, lib, pkgs, stdenv, linux-src, ... }:

let
  configFile = ./alphaplus-kernel.config;
  cacheDir = "/var/cache/alphaplus-ccache";
  cachedCompiler = compiler: buildPackages.writeShellScript "ccache-${baseNameOf compiler}" ''
    if [ -w ${cacheDir} ]; then
      export CCACHE_DIR=${cacheDir} CCACHE_UMASK=007
      exec ${lib.getExe buildPackages.ccache} ${compiler} "$@"
    fi
    exec ${compiler} "$@"
  '';
  hostCompiler = name: lib.getExe' buildPackages.stdenv.cc "${buildPackages.stdenv.cc.targetPrefix}${name}";

  kernel = pkgs.linuxKernel.manualConfig {
    version = "7.4.0-rc7-alphaplus";
    modDirVersion = "7.4.0-rc7";
    src = linux-src;
    configfile = configFile;
    allowImportFromDerivation = true;

    extraMeta = {
      description = "Linux kernel for LG G8 ThinQ (LM-G820N, sm8150-lg-alphaplus)";
      platforms = [ "aarch64-linux" ];
    };
  };
in
if stdenv.buildPlatform == stdenv.hostPlatform then kernel else kernel.overrideAttrs (old: {
  preConfigure = (old.preConfigure or "") + ''
    # The source output path changes with each revision, which would invalidate cached objects.
    ln -s "$PWD" "$NIX_BUILD_TOP/source"
    installMakeFlags=("''${makeFlags[@]}")
    makeFlags+=(
      "abs_srctree=$NIX_BUILD_TOP/source"
      "CC=${cachedCompiler (lib.getExe stdenv.cc.cc)}"
      "HOSTCC=${cachedCompiler (hostCompiler "cc")}"
      "HOSTCXX=${cachedCompiler (hostCompiler "c++")}"
    )
  '';
  # The installed Kbuild tree must refer to its source in the Nix store.
  postBuild = ''
    makeFlags=("''${installMakeFlags[@]}")
  '' + (old.postBuild or "");
})
