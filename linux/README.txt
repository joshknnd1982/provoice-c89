ProVoice on Linux
=================

First Byte ProVoice (Monologue for Windows), an American English voice, as a voice for Speech Dispatcher: for
Linda and Orca, and every program that speaks through Speech Dispatcher.
Made for Sona Linux and NixOS, on 64-bit Intel and AMD computers.

Install it from a release: download the .nix-closure.xz file, then

    xz -dc FILE.nix-closure.xz | sudo nix-store --import
    nix profile add STORE-PATH

STORE-PATH is the line in the release's .store-path.txt file. Or build it from
this repository's folder:

    nix-build -E 'with import <nixpkgs> { config.allowUnfree = true; }; callPackage ./package.nix { }'

Then add the voice for yourself, and hear it:

    provoice-voice-setup
    spd-say -o provoice "Hello"

provoice-voice-setup --remove takes it out again. For Fenrir, the screen reader
of the text consoles, there is one more command; it asks for your password:

    provoice-voice-setup --console

Rate, pitch, volume and voice are set in the screen reader. The engine's own
settings have a command. The first line lists them, the second changes one, and
the next words spoken have it:

    provoice-settings
    provoice-settings EndPause 100

Without Speech Dispatcher:

    provoice-say "Hello"
    provoice-say --voices

Files: sd_engine.c is the Speech Dispatcher module, the same in every engine's
repository; adapter.c connects this engine to it. test_module.py checks the
module the way the server talks to it, test_server.sh through a real server,
test_setup.sh the command that adds the voice,
test_latency.py how quickly it answers, test_languages.py whether a speech
recogniser understands it. ../nixos-module.nix adds the voice for everybody on
a NixOS computer.

License: the files in this folder are under the MIT license. That does not
cover the engine; see the README at the top of the repository.
