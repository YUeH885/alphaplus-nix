{ lib
, stdenv
, buildPackages
, coreutils
, fetchgit
, pkg-config
, makeWrapper
, glib
, opencore-amr
, vo-amrwbenc
, modemmanager
, libqmi
, iproute2
, pipewire
, util-linux
}:

stdenv.mkDerivation {
  pname = "imsd";
  version = "1.2.4";

  src = fetchgit {
    url = "https://forgejo.catcrafts.net/Catcrafts/imsd.git";
    rev = "d48c1017dad95f8623a92c0dfcc5968f956c52f6";
    hash = "sha256-GWHXLzlhvNEnGoTNXw4KT6KvMaCZDqFqrfqjsxWBedU=";
  };

  patches = [
    ./patches/ims-profile-requests-pcscf.patch
    ./patches/aka-resynchronize-with-auts.patch
    ./patches/ims-pani-uses-serving-duplex.patch
    ./patches/aka-honors-challenge-qop.patch
    ./patches/reinvite-handles-sdp-negotiation.patch
    ./patches/pipewire-media-drops-privileges-with-setpriv.patch
    ./patches/reconnect-when-ims-bearer-disconnects.patch
    ./patches/wake-for-ims-refresh.patch
    ./patches/refresh-reg-event-in-dialog.patch
  ];

  nativeBuildInputs = [ pkg-config makeWrapper ];
  buildInputs = [ glib ];
  strictDeps = true;

  buildPhase = ''
    runHook preBuild
    cxxFlags="-std=c++23 -fmodules -O2"
    gioFlags="$("$PKG_CONFIG" --cflags gio-2.0)"
    gioLibs="$("$PKG_CONFIG" --libs gio-2.0)"

    run_parallel() {
      printf '%s\n' "$@" | xargs -P "''${NIX_BUILD_CORES:-1}" -I{} bash -euo pipefail -c '{}'
    }

    "$CXX" $cxxFlags -x c++ -c ${stdenv.cc.cc}/include/c++/${stdenv.cc.cc.version}/bits/std.cc -o std.o

    # Stage 1: leaf partitions (depend only on std)
    run_parallel \
      "$CXX $cxxFlags -x c++ -c interfaces/Imsd-Util.cppm -o Imsd-Util.o" \
      "$CXX $cxxFlags -x c++ -c interfaces/Imsd-Sip.cppm -o Imsd-Sip.o" \
      "$CXX $cxxFlags -x c++ -c interfaces/Imsd-Sdp.cppm -o Imsd-Sdp.o" \
      "$CXX $cxxFlags -x c++ -c interfaces/Imsd-Sms.cppm -o Imsd-Sms.o" \
      "$CXX $cxxFlags $gioFlags -x c++ -c interfaces/ImsdBus.cppm -o ImsdBus.o"

    # Stage 2: partitions depending only on :Util
    run_parallel \
      "$CXX $cxxFlags -x c++ -c interfaces/Imsd-Aka.cppm -o Imsd-Aka.o" \
      "$CXX $cxxFlags -x c++ -c interfaces/Imsd-Ipsec.cppm -o Imsd-Ipsec.o" \
      "$CXX $cxxFlags -x c++ -c interfaces/Imsd-Qmi.cppm -o Imsd-Qmi.o"

    # Stage 3-5: dependent partitions & primary module interface
    "$CXX" $cxxFlags -x c++ -c interfaces/Imsd-Messages.cppm -o Imsd-Messages.o
    "$CXX" $cxxFlags -x c++ -c interfaces/Imsd-Engine.cppm -o Imsd-Engine.o
    "$CXX" $cxxFlags -x c++ -c interfaces/Imsd.cppm -o Imsd.o

    # Stage 6: implementation translation units
    run_parallel \
      "$CXX $cxxFlags $gioFlags -c implementations/main.cpp -o main.o" \
      "$CXX $cxxFlags -c implementations/media.cpp -o media.o" \
      "$CXX $cxxFlags $gioFlags -c implementations/dialerd.cpp -o dialerd.o" \
      "$CXX $cxxFlags -c implementations/pcscf.cpp -o pcscf.o"

    # Stage 7: link all binaries
    run_parallel \
      "$CXX -o imsd main.o Imsd*.o std.o $gioLibs" \
      "$CXX -o imsd-pcscf pcscf.o Imsd-*.o Imsd.o std.o" \
      "$CXX -o imsd-media media.o std.o" \
      "$CXX -o imsd-dialerd dialerd.o std.o $gioLibs"
    runHook postBuild
  '';

  doCheck = true;
  checkPhase = ''
    runHook preCheck
    hostCXX="${buildPackages.stdenv.cc}/bin/c++"
    hostStdCC="${buildPackages.stdenv.cc.cc}/include/c++/${buildPackages.stdenv.cc.cc.version}/bits/std.cc"
    cxxFlags="-std=c++23 -fmodules -O2"
    mkdir -p "$TMPDIR/host-tests"
    (
      cd "$TMPDIR/host-tests"
      run_parallel() {
        printf '%s\n' "$@" | xargs -P "''${NIX_BUILD_CORES:-1}" -I{} bash -euo pipefail -c '{}'
      }
      "$hostCXX" $cxxFlags -x c++ -c "$hostStdCC" -o std.o
      run_parallel \
        "$hostCXX $cxxFlags -x c++ -c $PWD_SRC/interfaces/Imsd-Util.cppm -o Imsd-Util.o" \
        "$hostCXX $cxxFlags -x c++ -c $PWD_SRC/interfaces/Imsd-Sip.cppm -o Imsd-Sip.o" \
        "$hostCXX $cxxFlags -x c++ -c $PWD_SRC/interfaces/Imsd-Sdp.cppm -o Imsd-Sdp.o" \
        "$hostCXX $cxxFlags -x c++ -c $PWD_SRC/interfaces/Imsd-Sms.cppm -o Imsd-Sms.o"
      run_parallel \
        "$hostCXX $cxxFlags -x c++ -c $PWD_SRC/interfaces/Imsd-Aka.cppm -o Imsd-Aka.o" \
        "$hostCXX $cxxFlags -x c++ -c $PWD_SRC/interfaces/Imsd-Ipsec.cppm -o Imsd-Ipsec.o" \
        "$hostCXX $cxxFlags -x c++ -c $PWD_SRC/interfaces/Imsd-Qmi.cppm -o Imsd-Qmi.o"
      "$hostCXX" $cxxFlags -x c++ -c "$PWD_SRC/interfaces/Imsd-Messages.cppm" -o Imsd-Messages.o
      "$hostCXX" $cxxFlags -x c++ -c "$PWD_SRC/interfaces/Imsd-Engine.cppm" -o Imsd-Engine.o
      "$hostCXX" $cxxFlags -x c++ -c "$PWD_SRC/interfaces/Imsd.cppm" -o Imsd.o

      suites=(Util Aka Ipsec Qmi Sip Sdp Sms Messages Engine)
      cmds=()
      for s in "''${suites[@]}"; do
        cmds+=("$hostCXX $cxxFlags -o test-$s $PWD_SRC/tests/$s/main.cpp Imsd-*.o Imsd.o std.o")
      done
      run_parallel "''${cmds[@]}"
      for s in "''${suites[@]}"; do
        "./test-$s"
      done
    )
    runHook postCheck
  '';

  preCheck = ''
    export PWD_SRC="$PWD"
  '';

  installPhase = ''
    runHook preInstall
    install -D -m755 -t "$out/bin" imsd imsd-dialerd imsd-media imsd-pcscf
    install -Dm755 packaging/ims-pdn-up.sh "$out/libexec/ims-pdn-up"
    install -Dm644 packaging/net.catcrafts.IMS1.conf "$out/share/dbus-1/system.d/net.catcrafts.IMS1.conf"
    install -Dm644 packaging/net.catcrafts.IMS1.policy "$out/share/polkit-1/actions/net.catcrafts.IMS1.policy"
    wrapProgram "$out/bin/imsd" \
      --prefix PATH : "${lib.makeBinPath [ modemmanager libqmi ]}"
    wrapProgram "$out/libexec/ims-pdn-up" \
      --prefix PATH : "${lib.makeBinPath [ modemmanager libqmi iproute2 ]}" \
      --set-default IMSD_PCSCF "$out/bin/imsd-pcscf"
    wrapProgram "$out/bin/imsd-media" \
      --prefix PATH : "${lib.makeBinPath [ coreutils pipewire util-linux ]}" \
      --prefix LD_LIBRARY_PATH : "${lib.makeLibraryPath [ opencore-amr vo-amrwbenc ]}"
    runHook postInstall
  '';

  meta = {
    description = "Userspace IMS and VoLTE for Qualcomm modems";
    homepage = "https://forgejo.catcrafts.net/Catcrafts/imsd";
    license = lib.licenses.gpl3Only;
    mainProgram = "imsd";
    platforms = lib.platforms.linux;
  };
}
