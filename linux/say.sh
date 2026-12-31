#!@shell@
# SPDX-License-Identifier: MIT
# Says a text with the @title@ voice, without Speech Dispatcher.
#   @command@-say [-v VOICE] [-r RATE] [-p PITCH] TEXT     rate, pitch: -100 to 100
#   @command@-say --voices
[ "${1-}" = --voices ] && exec "@out@/bin/sd_@module@" --voices
if [ $# = 0 ] || [ "$1" = --help ]; then
  echo "usage: @command@-say [-v VOICE] [-r RATE] [-p PITCH] TEXT"
  echo "       @command@-say --voices"
  exit 2
fi
f=$(@coreutils@/bin/mktemp --suffix=.wav) || exit 1
trap '@coreutils@/bin/rm -f "$f"' EXIT
"@out@/bin/sd_@module@" --wav "$f" "$@" && @pipewire@/bin/pw-play "$f"
