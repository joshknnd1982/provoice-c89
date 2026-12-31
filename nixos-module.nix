# ProVoice for everybody on a NixOS computer: a voice for every program that
# speaks through Speech Dispatcher. That is Orca and Linda, and also Fenrir on
# the text consoles, which has a Speech Dispatcher of its own, run by root.
#
# In the computer's configuration:
#
#   imports = [ /path/to/this/repository/nixos-module.nix ];
#
# Sona Linux names its other voices to Speech Dispatcher already. A plain NixOS
# lets Speech Dispatcher look for them, which it stops doing once a voice is
# named, so name eSpeak NG there too:
#
#   services.speechd.config = lib.mkBefore ''
#     AddModule "espeak-ng" "sd_espeak-ng" "espeak-ng.conf"
#     DefaultModule espeak-ng
#   '';
{ config, lib, pkgs, ... }:

let
  voice = pkgs.callPackage ./package.nix { };
in
{
  environment.systemPackages = [ voice ];
  services.speechd.enable = lib.mkDefault true;
  services.speechd.config = lib.mkAfter ''
    AddModule "provoice" "${voice}/libexec/speech-dispatcher-modules/sd_provoice" "provoice.conf"
  '';
  environment.etc."speech-dispatcher/modules/provoice.conf".source =
    "${voice}/etc/speech-dispatcher/modules/provoice.conf";
}
