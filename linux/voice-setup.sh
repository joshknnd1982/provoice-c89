#!@shell@
# SPDX-License-Identifier: MIT
# Adds the @title@ voice to your own Speech Dispatcher, or removes it.
set -eu
PATH=@coreutils@/bin:$PATH
conf=$HOME/.config/speech-dispatcher/modules/@module@.conf
bin=$HOME/.local/libexec/speech-dispatcher-modules/sd_@module@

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
  refresh "@title@ is no longer one of your voices." \
    "@title@ is removed. If your speechd.conf has an AddModule line for @module@, take it out."
  exit 0 ;;
*)
  echo "usage: @command@-voice-setup            add the @title@ voice for yourself"
  echo "       @command@-voice-setup --remove   remove it"
  echo "       @command@-voice-setup --spoken   add it, and say so aloud (the menu entry)"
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
cat > "$bin" <<END
#!/bin/sh
# made by @module@-voice-setup
for d in "\$HOME/.local/state/nix/profile" "\$HOME/.nix-profile" "/etc/profiles/per-user/\$(id -un)" /run/current-system/sw; do
  [ -x "\$d/bin/sd_@module@" ] && exec "\$d/bin/sd_@module@" "\$@"
done
exec "@out@/bin/sd_@module@" "\$@"
END
chmod 755 "$bin"
refresh "@title@ is ready. Choose it in Sona Manager, Speech, or try: spd-say -o @module@ hello" \
  "@title@ is ready. If your speechd.conf has AddModule lines, add this one:
AddModule \"@module@\" \"$bin\" \"@module@.conf\""
if [ -n "$spoken" ]; then
  # in the new voice itself: hearing it is the proof that it works
  spd-say -o @module@ "@title@ is ready. Choose it in Sona Manager, Speech." || true
fi
