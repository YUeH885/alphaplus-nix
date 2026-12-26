{ lib, stdenv, cmake, ninja, pkg-config, alsa-lib, pipewire, qt6, qtbaseHost ? null }:

stdenv.mkDerivation {
  pname = "alphaplus-audio-tuning";
  version = "1.0.0";
  src = ./.;
  strictDeps = true;
  dontWrapQtApps = true;

  nativeBuildInputs = [ cmake ninja pkg-config ];
  buildInputs = [ alsa-lib pipewire qt6.qtbase qt6.qtdeclarative ];
  cmakeFlags = lib.optional (qtbaseHost != null)
    "-DCMAKE_AUTOMOC_EXECUTABLE=${qtbaseHost}/libexec/moc";

  meta = {
    description = "Plasma audio tuning widget for the LG G8 ThinQ";
    license = lib.licenses.gpl2Plus;
    platforms = lib.platforms.linux;
  };
}
