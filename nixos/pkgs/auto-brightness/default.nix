{ lib
, stdenv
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
  pname = "alphaplus-auto-brightness";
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

  meta = {
    description = "Stock display brightness policy and Plasma tray control for the LG G8 ThinQ";
    license = lib.licenses.gpl2Plus;
    platforms = lib.platforms.linux;
  };
}
