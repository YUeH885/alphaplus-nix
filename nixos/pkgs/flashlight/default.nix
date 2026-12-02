{ lib, stdenv, cmake, ninja, qt6, qtbaseHost ? null }:

stdenv.mkDerivation {
  pname = "alphaplus-flashlight";
  version = "1.0.0";
  src = ./.;
  strictDeps = true;
  dontWrapQtApps = true;

  nativeBuildInputs = [ cmake ninja ];
  buildInputs = [ qt6.qtbase qt6.qtdeclarative ];
  cmakeFlags = lib.optional (qtbaseHost != null)
    "-DCMAKE_AUTOMOC_EXECUTABLE=${qtbaseHost}/libexec/moc";

  meta = {
    description = "Plasma flashlight widget for the LG G8 ThinQ";
    license = lib.licenses.gpl2Plus;
    platforms = lib.platforms.linux;
  };
}
