{
  hexagonrpc,
  lib,
  linux-src,
  stdenv,
}:

stdenv.mkDerivation {
  pname = "alphaplus-face3d";
  version = "1.0.0";

  src = lib.fileset.toSource {
    root = ./.;
    fileset = lib.fileset.unions [
      ./client.c
      ./proxy.h
      ./qsee.c
      ./qsee.h
      ./rpc.c
    ];
  };

  strictDeps = true;
  buildInputs = [ hexagonrpc ];

  buildPhase = ''
    runHook preBuild

    for header in linux/dma-heap.h linux/tee.h misc/fastrpc.h; do
      install -D "${linux-src}/include/uapi/$header" "include/$header"
    done

    $CC -std=gnu11 -O2 -Wall -Wextra -Werror -Iinclude \
      -o face3d-client client.c qsee.c rpc.c -lhexagonrpc

    runHook postBuild
  '';

  installPhase = ''
    runHook preInstall

    install -Dm755 face3d-client "$out/bin/face3d-client"

    runHook postInstall
  '';

  meta = {
    description = "Native Linux client for LG SM8150 Face3D initialization";
    license = lib.licenses.gpl2Plus;
    platforms = [ "aarch64-linux" ];
  };
}
