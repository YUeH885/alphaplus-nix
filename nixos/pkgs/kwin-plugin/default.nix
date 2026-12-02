{ lib
, stdenv
, buildPackages
, cmake
, ninja
, pkg-config
, kdePackages
, qt6
, wayland
, libepoxy
, libdrm
, vulkan-headers
, vulkan-loader
, qtbaseHost ? null
}:

stdenv.mkDerivation {
  pname = "alphaplus-kwin-plugin";
  inherit (kdePackages.kwin) version;

  src = ./.;
  strictDeps = true;
  dontWrapQtApps = true;
  nativeBuildInputs = [ cmake ninja pkg-config ];
  buildInputs = [
    kdePackages.kwin
    kdePackages.extra-cmake-modules
    kdePackages.kconfig
    kdePackages.kcoreaddons
    kdePackages.kwindowsystem
    qt6.qtbase
    qt6.qtdeclarative
    wayland
    libepoxy
    libdrm
    vulkan-headers
    vulkan-loader
  ];
  cmakeFlags = [
    "-DKWIN_PLUGIN_DIR=${qt6.qtbase.qtPluginPrefix}/kwin/plugins"
  ] ++ lib.optional (qtbaseHost != null)
    "-DCMAKE_AUTOMOC_EXECUTABLE=${qtbaseHost}/libexec/moc";

  doCheck = true;
  checkPhase = ''
    runHook preCheck
    ${buildPackages.stdenv.cc}/bin/c++ -std=c++20 -O2 -Wall -Wextra -Werror \
      -I"$src/src" "$src/tests/test_sw43410brightness.cpp" -o test_sw43410brightness
    ./test_sw43410brightness
    runHook postCheck
  '';

  meta = {
    description = "Unified KWin device integration plugin and auto-brightness tray applet for the LG G8 ThinQ";
    license = lib.licenses.gpl2Plus;
    platforms = lib.platforms.linux;
  };
}
