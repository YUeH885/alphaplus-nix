{
  lib,
  stdenv,
  buildPackages,
  fetchFromGitHub,
  meson,
  ninja,
  pkg-config,
  libva,
  libdrm,
  libgbm,
  libglvnd,
  vulkan-headers,
  vulkan-loader,
}:

stdenv.mkDerivation {
  pname = "qcom-va-driver";
  version = "1.2.0-unstable-2026-12-11";

  src = fetchFromGitHub {
    owner = "radxa-pkg";
    repo = "qcom-va-driver";
    rev = "f71edf3e38431fc23644f52c6f9db9772535cbe6";
    hash = "sha256-jbPdMjonNDDZ498qI8D++48HVm5T2hu13mHllJHuJM8=";
  };

  patches = [
    ./vulkan-vpp-32bit-ssbo.patch
    ./decoder-drc.patch
    ./encoder-frame-timestamps.patch
  ];

  strictDeps = true;

  nativeBuildInputs = [
    meson
    ninja
    pkg-config
    buildPackages.glslang
  ];

  buildInputs = [
    libva
    libdrm
    libgbm
    libglvnd
    vulkan-headers
    vulkan-loader
  ];

  mesonFlags = [
    "-Dcdsp_vpp=disabled"
    "-Dgpu_copy=enabled"
    "-Dvulkan_vpp=enabled"
    "-Dvpp_backend=auto"
    "-Dv4l2_symlink=true"
    "-Dtests=false"
  ];

  meta = {
    description = "VA-API backend for Qualcomm Iris via Linux V4L2 stateful M2M";
    homepage = "https://github.com/radxa-pkg/qcom-va-driver";
    license = lib.licenses.mit;
    platforms = [ "aarch64-linux" ];
  };
}
