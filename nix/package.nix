{
  lib,
  stdenv,
  callPackage,
  fetchurl,
  runCommand,
  wayland,
  wayland-protocols,
  pipewire,
  fftw,
  cmake,
  curl,
  glib,
  kdePackages,
  libpulseaudio,
  ffmpeg,
  nlohmann_json,
  openssl,
  icu,
  opencv,
  pkg-config,
  python3,
  src,
  # DTLN echo cancellation builds TensorFlow Lite 2.14 from source and fetches
  # its model weights. Recording is not supported by the niri launcher, so this
  # stays off unless someone is testing the retained upstream audio code.
  withAec ? false,
}:
let
  aecRuntime = callPackage ./aec-runtime.nix { };
  aecModels = runCommand "hyprcapture-dtln-models" { } ''
    mkdir -p "$out"
    cp ${fetchurl { url = "https://raw.githubusercontent.com/breizhn/DTLN-aec/9d24e128b4f409db18227b8babb343016625921f/pretrained_models/dtln_aec_256_1.tflite"; sha256 = "4a3a588b69fd79d837bc068b579a26faa92cac39dddbb00001d2dc1c3d869d60"; }} "$out/dtln_aec_256_1.tflite"
    cp ${fetchurl { url = "https://raw.githubusercontent.com/breizhn/DTLN-aec/9d24e128b4f409db18227b8babb343016625921f/pretrained_models/dtln_aec_256_2.tflite"; sha256 = "fa2590243aad1bf893c5be45b20709e8c50feec65e3604d1d52bae6eeddc23d3"; }} "$out/dtln_aec_256_2.tflite"
    cp ${fetchurl { url = "https://raw.githubusercontent.com/breizhn/DTLN-aec/9d24e128b4f409db18227b8babb343016625921f/pretrained_models/dtln_aec_512_1.tflite"; sha256 = "569f7c3cfac96b1e093229c3ca10b5d892f5b1906105b644e457f8245b4f7383"; }} "$out/dtln_aec_512_1.tflite"
    cp ${fetchurl { url = "https://raw.githubusercontent.com/breizhn/DTLN-aec/9d24e128b4f409db18227b8babb343016625921f/pretrained_models/dtln_aec_512_2.tflite"; sha256 = "fb423d867ab25d5f4716bd369c7126b6c84926175c019b832e71bf21de0e9907"; }} "$out/dtln_aec_512_2.tflite"
  '';
in stdenv.mkDerivation {
  pname = "niricapture";
  version = "0.7.0";
  inherit src;

  nativeBuildInputs = [
    cmake
    wayland
    pkg-config
    python3
    kdePackages.wrapQtAppsHook
  ];

  buildInputs = [
    wayland
    wayland-protocols
    pipewire
    fftw
    ffmpeg
    glib
    kdePackages.layer-shell-qt
    kdePackages.qtbase
    kdePackages.qtsvg
    libpulseaudio
    nlohmann_json
    openssl
    icu
    opencv
  ];

  cmakeFlags = [
    "-DBUILD_TESTING=OFF"
    "-DNIRICAPTURE_BUILD_PLUGIN=OFF"
    "-DHYPRCAPTURE_USE_SYSTEM_OPENCV=ON"
    "-DHYPRCAPTURE_GAINMAP_HEIC=OFF"
    "-DHYPRCAPTURE_DEFAULT_HELPER_PATH=${builtins.placeholder "out"}/bin/hyprcapture-ui"
    "-DHYPRCAPTURE_TRUSTED_BIN_DIRS=${lib.makeBinPath [ ffmpeg curl ]}"
  ]
  ++ lib.optionals withAec [
    "-DHYPRCAPTURE_AEC_MODEL_DIR=${aecModels}"
    "-DHYPRCAPTURE_TFLITE_LIBRARY=${aecRuntime}/lib/libtensorflowlite_c.so"
  ];

  # The niri build installs the launcher, the Qt helper, and the OCR companion.
  postInstall = ''
    test -x "$out/bin/niricapture-launch"
    test -x "$out/bin/hyprcapture-ui"
    test -x "$out/bin/hyprcapture-ocr"
  '';

  doCheck = false;

  meta = {
    description = "Screenshot capture and annotation for the niri Wayland compositor";
    license = lib.licenses.gpl3Only;
    platforms = lib.platforms.linux;
    mainProgram = "niricapture-launch";
  };
}
