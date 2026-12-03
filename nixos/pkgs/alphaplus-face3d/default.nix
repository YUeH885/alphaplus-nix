{
  fetchurl,
  lib,
  llvmPackages,
  linux-src,
  stdenvNoCC,
  unzip,
}:

let
  ndk = fetchurl {
    url = "https://dl.google.com/android/repository/android-ndk-r27-linux.zip";
    hash = "sha256-Lxfri8v9xAIBwLNumnCCb80lJKt6KiNeLHEYbDAtodw=";
  };
  ndkRoot = "android-ndk-r27/toolchains/llvm/prebuilt/linux-x86_64";
  resourceDir = "${ndkRoot}/lib/clang/18";
in
stdenvNoCC.mkDerivation {
  pname = "alphaplus-face3d-android";
  version = "1.0.0";

  src = lib.fileset.toSource {
    root = ./.;
    fileset = lib.fileset.unions [ ./hal.c ./ion.c ./qsee.c ./rpc.c ];
  };

  strictDeps = true;
  dontPatchELF = true;
  nativeBuildInputs = [
    llvmPackages.clang-unwrapped
    llvmPackages.lld
    unzip
  ];

  buildPhase = ''
    runHook preBuild

    # The Android target headers and libraries are independent of the NDK host tools.
    unzip -q ${ndk} '${ndkRoot}/sysroot/usr/include/*' \
      '${ndkRoot}/sysroot/usr/lib/aarch64-linux-android/30/*' \
      '${resourceDir}/include/*' '${resourceDir}/lib/linux/libclang_rt.builtins-aarch64-android.a'
    android_cc() {
      clang --target=aarch64-linux-android30 --sysroot="$PWD/${ndkRoot}/sysroot" \
        -resource-dir "$PWD/${resourceDir}" --rtlib=compiler-rt --unwindlib=none \
        -fuse-ld=lld "$@"
    }

    for header in linux/dma-buf.h linux/dma-heap.h linux/tee.h misc/fastrpc.h; do
      install -D "${linux-src}/include/uapi/$header" "include/$header"
    done

    android_cc -std=gnu11 -Iinclude -O2 -Wall -Wextra -Werror \
      -fPIC -shared -Wl,-soname,libQSEEComAPI.so -o libQSEEComAPI.so qsee.c
    android_cc -std=gnu11 -Iinclude -O2 -Wall -Wextra -Werror \
      -fPIC -shared -Wl,-soname,libion.so -o libion.so ion.c
    android_cc -std=gnu11 -Iinclude -O2 -Wall -Wextra -Werror \
      -fPIC -shared -Wl,-soname,libcdsprpc.so -o libcdsprpc.so rpc.c
    android_cc -std=gnu11 -O2 -Wall -Wextra -Werror -fPIE -pie \
      -Wl,--dynamic-linker=/apex/com.android.runtime/bin/linker64 \
      -o face3d-hal hal.c -ldl

    runHook postBuild
  '';

  installPhase = ''
    runHook preInstall
    install -Dm755 face3d-hal "$out/bin/face3d-hal"
    install -Dt "$out/lib" libQSEEComAPI.so libion.so libcdsprpc.so
    runHook postInstall
  '';

  meta = {
    description = "Android ABI adapters for the LG stock Face3D HAL";
    license = lib.licenses.gpl2Plus;
    platforms = [ "aarch64-linux" ];
  };
}
