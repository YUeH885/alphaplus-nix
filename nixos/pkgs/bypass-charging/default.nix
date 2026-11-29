{ lib, stdenv, cmake, ninja, makeWrapper, kdePackages, qt6, qtbaseHost ? null }:

stdenv.mkDerivation {
  pname = "alphaplus-bypass-charging";
  version = "1.0.0";
  src = ./.;
  strictDeps = true;
  dontWrapQtApps = true;

  nativeBuildInputs = [ cmake ninja makeWrapper ];
  buildInputs = [ kdePackages.kauth kdePackages.kcoreaddons qt6.qtbase qt6.qtdeclarative ];
  cmakeFlags = lib.optional (qtbaseHost != null)
    "-DCMAKE_AUTOMOC_EXECUTABLE=${qtbaseHost}/libexec/moc";

  postFixup = ''
    wrapProgram "$out/libexec/alphaplus-charge-control" \
      --prefix QT_PLUGIN_PATH : ${kdePackages.kauth}/${qt6.qtbase.qtPluginPrefix}
  '';

  meta = {
    description = "Persistent Plasma charge limits and bypass charging for the LG G8 ThinQ";
    license = lib.licenses.gpl2Plus;
    platforms = lib.platforms.linux;
  };
}
