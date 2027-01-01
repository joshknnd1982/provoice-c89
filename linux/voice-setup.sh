#!@shell@
# SPDX-License-Identifier: MIT
# Adds the @title@ voice to your own Speech Dispatcher, or removes it.
set -eu
PATH=@coreutils@/bin:$PATH
me=@command@-voice-setup

# The menu entry has no terminal to read, so what happens is said aloud.
spoken= told=
if [ "${1-}" = --spoken ]; then spoken=1; shift; fi
aloud() {
  told=1
  [ -z "$spoken" ] || spd-say -w "$1" > /dev/null 2>&1 || true
}
trouble() { echo "$1" >&2; aloud "$1"; exit 1; }
ended() {                               # whatever it was that went wrong
  [ "$1" = 0 ] || [ -n "$told" ] \
    || aloud "The @title@ voice could not be added. Start $me in a terminal to read why."
}
trap 'ended $?' EXIT

# Fenrir, the screen reader of the text consoles, runs as root and has a
# Speech Dispatcher of its own, which reads root's settings.
console=
if [ "${1-}" = --console ]; then
  shift
  [ "$(id -u)" = 0 ] || exec sudo "@out@/bin/$me" --console "$@"
  HOME=$(echo ~root)
  export HOME
  unset XDG_CONFIG_HOME
  console=1
fi
conf=$HOME/.config/speech-dispatcher/modules/@module@.conf
bin=$HOME/.local/libexec/speech-dispatcher-modules/sd_@module@
kept=$HOME/.local/state/$me             # for root: keeps Nix from deleting the voice

ours() {
  [ ! -e "$bin" ] && return
  case $(cat "$bin") in *"# made by @module@-voice-setup"*) ;; *) return 1 ;; esac
}

release() {                             # what an earlier setup for root had kept
  rm -f "$kept"
  [ -e "$bin" ] && command -v nix-store > /dev/null || return 0
  line=$(tail -n 1 "$bin")
  line=${line#exec \"}
  nix-store --query --roots "${line%/bin/sd_*}" 2> /dev/null | while read -r link _; do
    case $link in */gcroots/@command@-voice) rm -f "$link" ;; esac
  done || true
}

again() {                               # Fenrir reads its voices as it starts; one that is closed stays closed
  [ -z "$console" ] || systemctl try-restart fenrir.service 2> /dev/null || true
}

# Sona names the engines in your own folder to Speech Dispatcher by itself.
if command -v sona > /dev/null; then sona=1; else sona=; fi
refresh() {
  if [ -n "$sona" ]; then
    sona speech-refresh || true
    echo "$1"
  else
    echo "$2"
  fi
}

case ${1-} in
"") ;;
--remove)
  ours || trouble "$bin was not made by this command, so it stays."
  [ -z "$console" ] || release
  rm -f "$bin"
  # settings that somebody changed are theirs, and stay
  if [ -e "$conf" ] && [ "$(cat "$conf")" = "$(cat "@out@/etc/speech-dispatcher/modules/@module@.conf")" ]; then
    rm -f "$conf"
  fi
  refresh "@title@ is no longer one of the voices${console:+ of the text consoles}." \
    "@title@ is removed. If your speechd.conf has an AddModule line for @module@, take it out."
  aloud "@title@ is removed."
  again
  exit 0 ;;
*)
  echo "usage: $me            add the @title@ voice for yourself"
  echo "       $me --remove   remove it"
  echo "       $me --spoken   add it, and say aloud what happens (the menu entry)"
  echo "       $me --console  add it for the text consoles too, where Fenrir reads;"
  echo "                       it asks for your password. --console --remove removes it there"
  told=1
  [ "$1" = --help ] && exit 0
  exit 2 ;;
esac

ours || trouble "@title@ was there already, and was not added by this command. Nothing was changed. The file is $bin."
# Where the installed program is, so that the voice follows its updates.
here=$(command -v sd_@module@ || echo "@out@/bin/sd_@module@")
mkdir -p "${conf%/*}" "${bin%/*}"
[ -e "$conf" ] || install -m644 "@out@/etc/speech-dispatcher/modules/@module@.conf" "$conf"
if [ -n "$console" ]; then
  # root runs the installed copy itself, never one that a person could change
  release
  if command -v nix-store > /dev/null; then
    mkdir -p "${kept%/*}"
    nix-store --realise "@out@" --add-root "$kept" > /dev/null || true
  fi
  printf '#!/bin/sh\n# made by @module@-voice-setup\nexec "%s" "$@"\n' "@out@/bin/sd_@module@" > "$bin"
else cat > "$bin" <<END
#!/bin/sh
# made by @module@-voice-setup
for d in "${here%/*}" "\$HOME/.local/state/nix/profile/bin" "\$HOME/.nix-profile/bin"; do
  [ -x "\$d/sd_@module@" ] && exec "\$d/sd_@module@" "\$@"
done
exec "@out@/bin/sd_@module@" "\$@"
END
fi
chmod 755 "$bin"
if [ -n "$console" ]; then
  refresh "@title@ is ready on the text consoles. Fenrir starts anew now if it is running, and its speech module can be set to @module@." \
    "@title@ is ready for programs that root runs. If root's speechd.conf has AddModule lines, add this one:
AddModule \"@module@\" \"$bin\" \"@module@.conf\""
  aloud "@title@ is ready on the text consoles."
  again
  exit 0
fi
refresh "@title@ is ready. Choose it in Sona Manager, Speech, or try: spd-say -o @module@ hello" \
  "@title@ is ready. If your speechd.conf has AddModule lines, add this one:
AddModule \"@module@\" \"$bin\" \"@module@.conf\""
if [ -n "$spoken" ]; then
  if [ -n "$sona" ]; then where="Sona Manager, Speech"; else where="your screen reader's speech settings"; fi
  # in the new voice itself: hearing it is the proof that it works
  spd-say -o @module@ "@title@ is ready. Choose it in $where." || aloud "@title@ is ready. Choose it in $where."
fi
