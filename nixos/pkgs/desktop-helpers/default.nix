{ lib
, stdenv
, buildPackages
, python3
, makeWrapper
, pipewire
}:

let
  commonModules = with python3.pkgs; requiredPythonModules [
    dbus-python
    pygobject3
  ];
  touchpadModules = with python3.pkgs; requiredPythonModules [
    dbus-python
    pygobject3
    evdev
    libevdev
  ];
in
stdenv.mkDerivation {
  pname = "alphaplus-desktop-helpers";
  version = "1.0.0";

  src = lib.fileset.toSource {
    root = ./.;
    fileset = lib.fileset.unions [
      ./src/audio-orientation.py
      ./src/kwin_helper.py
      ./src/screen_lock.py
      ./src/touchpad.py
      ./tests/test_helpers.py
    ];
  };

  nativeBuildInputs = [ makeWrapper buildPackages.python3 ];
  buildInputs = [ python3 ];

  doCheck = true;
  checkPhase = ''
    runHook preCheck
    python3 -m unittest discover -s tests -v
    runHook postCheck
  '';

  installPhase = ''
    runHook preInstall
    mkdir -p $out/bin $out/lib

    cp src/kwin_helper.py src/screen_lock.py $out/lib/

    install -Dm755 src/audio-orientation.py "$out/bin/alphaplus-audio-orientation"
    wrapProgram "$out/bin/alphaplus-audio-orientation" \
      --prefix PATH : "${lib.makeBinPath [ pipewire ]}" \
      --prefix PYTHONPATH : "$out/lib:${lib.makeSearchPath python3.sitePackages commonModules}"

    install -Dm755 src/touchpad.py "$out/bin/alphaplus-touchpad"
    wrapProgram "$out/bin/alphaplus-touchpad" \
      --prefix PYTHONPATH : "$out/lib:${lib.makeSearchPath python3.sitePackages touchpadModules}"
    runHook postInstall
  '';

  meta = with lib; {
    description = "Hardware orientation and touchpad interception helpers for LM-G820N";
    license = licenses.gpl2Plus;
    platforms = platforms.linux;
  };
}
