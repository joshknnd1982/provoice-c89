# ProVoice for Speech Dispatcher, on NixOS and Sona Linux.
#
#   nix-build -E 'with import <nixpkgs> { config.allowUnfree = true; }; callPackage ./package.nix { }'
#
# What it installs:
#   bin/sd_provoice               the Speech Dispatcher module (linux/)
#   bin/provoice-say       says a text without Speech Dispatcher
#   bin/provoice-voice-setup   adds the voice to your own Speech Dispatcher
#   bin/provoice-settings  the engine's own settings
# nixos-module.nix adds the voice for everybody on a computer.
#
# License: this repository gives no license for the engine, which was rebuilt
# from a commercial program or carries data from one (README.md), so the
# package says "unfree". The files in linux/ are under the MIT license.
{ lib, stdenv, python3, coreutils, pipewire }:

stdenv.mkDerivation {
  pname = "provoice-speechd";
  version = "1.0.0";
  src = lib.cleanSource ./.;

  nativeBuildInputs = [ python3 ];
  dontConfigure = true;

  buildPhase = ''
    runHook preBuild
    make -j$NIX_BUILD_CORES CC=$CC libprovoice.a
    $CC -std=gnu11 -O2 -Wall -Wextra -Ilinux -Iinclude -Isrc -o sd_provoice \
      linux/sd_engine.c linux/adapter.c libprovoice.a -lpthread -lm
    runHook postBuild
  '';

  doCheck = true;
  checkPhase = ''
    runHook preCheck
    make -j$NIX_BUILD_CORES CC=$CC test
    python3 linux/test_module.py ./sd_provoice
    runHook postCheck
  '';

  installPhase = ''
    runHook preInstall
    install -Dm755 sd_provoice $out/bin/sd_provoice
    mkdir -p $out/libexec/speech-dispatcher-modules
    ln -s $out/bin/sd_provoice $out/libexec/speech-dispatcher-modules/sd_provoice
    install -Dm644 linux/provoice.conf $out/etc/speech-dispatcher/modules/provoice.conf
    for f in say settings voice-setup; do
      substitute linux/$f.sh $out/bin/provoice-$f \
        --subst-var-by shell ${stdenv.shell} --subst-var out \
        --subst-var-by coreutils ${coreutils} \
        --subst-var-by module provoice --subst-var-by command provoice \
        --subst-var-by title "ProVoice"
      chmod 755 $out/bin/provoice-$f
    done
    mkdir -p $out/share/applications
    substitute linux/voice-setup.desktop $out/share/applications/provoice-voice-setup.desktop \
      --subst-var-by command provoice --subst-var-by title "ProVoice"
    runHook postInstall
  '';

  passthru.speechdModules = [ "provoice" ];

  meta = {
    description = "First Byte ProVoice (Monologue for Windows), an American English voice, for Speech Dispatcher";
    homepage = "https://github.com/joshknnd1982/provoice-c89";
    license = lib.licenses.unfree;
    platforms = [ "x86_64-linux" ];
    mainProgram = "provoice-say";
  };
}
