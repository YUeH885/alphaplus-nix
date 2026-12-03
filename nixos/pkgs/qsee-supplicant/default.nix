{
  lib,
  stdenv,
  fetchFromGitHub,
}:

stdenv.mkDerivation (finalAttrs: {
  pname = "qsee-supplicant";
  version = "0.1.1";

  src = fetchFromGitHub {
    owner = "wrobelda";
    repo = "qsee-supplicant";
    rev = "36e06680cf7f690fccbdcd07abc2a64c4bb061d8";
    hash = "sha256-UGnO3io7uC22a1hDXpVwliWchkErDRLPcjXV3Xqv868=";
  };

  strictDeps = true;
  enableParallelBuilding = true;
  makeFlags = [ "CC=${stdenv.cc.targetPrefix}cc" ];
  doCheck = stdenv.buildPlatform.canExecute stdenv.hostPlatform;

  installPhase = ''
    runHook preInstall
    make install-bin SBINDIR="$out/bin"
    runHook postInstall
  '';

  meta = with lib; {
    description = "Userspace supplicant and application loader for Qualcomm QSEECom TEE";
    homepage = "https://github.com/wrobelda/qsee-supplicant";
    license = licenses.bsd2;
    mainProgram = "qsee-supplicant";
    platforms = platforms.linux;
  };
})
