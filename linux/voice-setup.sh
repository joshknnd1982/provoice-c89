#!@shell@
# SPDX-License-Identifier: MIT
# Adds the @title@ voice to your own Speech Dispatcher, or removes it.
set -eu
PATH=@coreutils@/bin:$PATH

# Fenrir, the screen reader of the text consoles, runs as root and has a
# Speech Dispatcher of its own, which reads root's settings.
if [ "${1-}" = --console ]; then
  shift
  [ "$(id -u)" = 0 ] || exec sudo "@out@/bin/@command@-voice-setup" --console "$@"
  export HOME=/root
  unset XDG_CONFIG_HOME
  console=1
  # root runs the installed copy itself, never one that a person could change
  if [ "${1-}" = --remove ]; then rm -f /nix/var/nix/gcroots/@command@-voice
  elif command -v nix-store > /dev/null; then
    nix-store --realise "@out@" --add-root /nix/var/nix/gcroots/@command@-voice > /dev/null || true
  fi
fi
conf=$HOME/.config/speech-dispatcher/modules/@module@.conf
bin=$HOME/.local/libexec/speech-dispatcher-modules/sd_@module@

again() {                               # Fenrir reads its voices as it starts
  if [ -n "${console-}" ] && systemctl --quiet is-active fenrir.service 2> /dev/null; then
    systemctl restart fenrir.service
  fi
}

refresh() {
  # Sona names the engines in your own folder to Speech Dispatcher by itself.
  if [ -x /run/current-system/sw/bin/sona ]; then
    /run/current-system/sw/bin/sona speech-refresh || true
    echo "$1"
  else
    echo "$2"
  fi
}

# The menu entry has no terminal to read, so what happened is said aloud.
spoken=
if [ "${1-}" = --spoken ]; then spoken=1; shift; fi

case ${1-} in
"") ;;
--remove)
  if [ -e "$bin" ] && ! grep -q '@module@-voice-setup' "$bin"; then
    echo "$bin was not made by this command, so it stays." >&2
    exit 1
  fi
  rm -f "$conf" "$bin"
  refresh "@title@ is no longer one of the voices${console:+ of the text consoles}." \
    "@title@ is removed. If your speechd.conf has an AddModule line for @module@, take it out."
  again
  exit 0 ;;
*)
  echo "usage: @command@-voice-setup            add the @title@ voice for yourself"
  echo "       @command@-voice-setup --remove   remove it"
  echo "       @command@-voice-setup --spoken   add it, and say so aloud (the menu entry)"
  echo "       @command@-voice-setup --console  add it for the text consoles too, where Fenrir reads;"
  echo "                       it asks for your password. --console --remove removes it there"
  [ "$1" = --help ] && exit 0
  exit 2 ;;
esac

if [ -e "$bin" ] && ! grep -q '@module@-voice-setup' "$bin"; then
  echo "$bin is there already, and was not made by this command. Nothing was changed." >&2
  [ -z "$spoken" ] || spd-say "@title@ was there already. Nothing was changed." || true
  exit 1
fi
mkdir -p "${conf%/*}" "${bin%/*}"
[ -e "$conf" ] || install -m644 "@out@/etc/speech-dispatcher/modules/@module@.conf" "$conf"
# The installed program first, so that the voice follows its updates.
if [ -n "${console-}" ]; then
  printf '#!/bin/sh\n# made by @module@-voice-setup\nexec "%s" "$@"\n' "@out@/bin/sd_@module@" > "$bin"
else cat > "$bin" <<END
#!/bin/sh
# made by @module@-voice-setup
for d in "\$HOME/.local/state/nix/profile" "\$HOME/.nix-profile" "/etc/profiles/per-user/\$(id -un)" /run/current-system/sw; do
  [ -x "\$d/bin/sd_@module@" ] && exec "\$d/bin/sd_@module@" "\$@"
done
exec "@out@/bin/sd_@module@" "\$@"
END
fi
chmod 755 "$bin"
if [ -n "${console-}" ]; then
  refresh "@title@ is ready on the text consoles. Fenrir starts anew now, and its speech module can be set to @module@." \
    "@title@ is ready for programs that root runs. If root's speechd.conf has AddModule lines, add this one:
AddModule \"@module@\" \"$bin\" \"@module@.conf\""
  again
  exit 0
fi
refresh "@title@ is ready. Choose it in Sona Manager, Speech, or try: spd-say -o @module@ hello" \
  "@title@ is ready. If your speechd.conf has AddModule lines, add this one:
AddModule \"@module@\" \"$bin\" \"@module@.conf\""
if [ -n "$spoken" ]; then
  # in the new voice itself: hearing it is the proof that it works
  spd-say -o @module@ "@title@ is ready. Choose it in Sona Manager, Speech." || true
fi
