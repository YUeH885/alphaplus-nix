{ libcamera, libssc, onnxruntime, buildPackages }:

libcamera.overrideAttrs (oldAttrs: {
  pname = "libcamera-alphaplus";

  buildInputs = (oldAttrs.buildInputs or [ ]) ++ [
    libssc
    onnxruntime
  ];

  mesonFlags = (oldAttrs.mesonFlags or [ ]) ++ [ "-Dpipelines=qcom,uvcvideo" "-Dipas=[]" "-Dandroid=disabled" ];

  patches = (oldAttrs.patches or [ ]) ++ [
    ./patches/0001-libcamera-v4l2-expose-device-ioctl-sequence-offset-a.patch
    ./patches/0002-libcamera-sensor-add-LG-G8-sensor-helpers-and-ancill.patch
    ./patches/0003-libcamera-add-draft-flash-controls.patch
    ./patches/0004-qcam-add-zoom-and-tap-focus.patch
    ./patches/0005-meson-register-qcom-pipeline.patch
  ];

  postPatch = (oldAttrs.postPatch or "") + ''
    rm -rf src/libcamera/pipeline/qcom
    cp -r --no-preserve=mode ${./pipeline-qcom} src/libcamera/pipeline/qcom
  '';

  postBuild = (oldAttrs.postBuild or "") + ''
    srcDir="."
    if [ ! -f "$srcDir/include/libcamera/geometry.h" ]; then
      srcDir=".."
    fi
    ${buildPackages.stdenv.cc}/bin/c++ -std=c++17 -O2 -Wall -Wextra -Werror \
      -I"$srcDir/include" -I"${./pipeline-qcom}" \
      ${./tests/test_qcom_algos.cpp} \
      -o "$TMPDIR/test_qcom_algos"
    "$TMPDIR/test_qcom_algos"
  '';

  postInstall = (oldAttrs.postInstall or "") + ''
    # wrapQtAppsHook wraps executable files found in libexec. Preserve the preload library.
    if [ -f "$out/libexec/libcamera/v4l2-compat.so" ]; then
      chmod a-x "$out/libexec/libcamera/v4l2-compat.so"
    fi
  '';
})
