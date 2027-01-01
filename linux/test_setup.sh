#!/bin/sh
# SPDX-License-Identifier: MIT
# test_setup.sh PACKAGE MODULE COMMAND: the voice-setup command, with stand-ins
# for the programs that it starts. With --root it is root's part, for Fenrir;
# that writes into root's folder, so run it only on a computer made for tests.
set -u
as_root=
if [ "$1" = --root ]; then as_root=1; shift; fi
pkg=$(cd "$1" && pwd -P) module=$2 command=$3
setup=$pkg/bin/$command-voice-setup
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
bad=0
ok() { echo "ok    $1"; }
fail() { echo "FAIL  $1"; bad=$((bad + 1)); }
check() { if [ "$1" = 0 ]; then ok "$2"; else fail "$2"; fi; }
stand_in() {                             # NAME: a program that only writes down how it was started
  mkdir -p "$work/$1"
  printf '#!/bin/sh\necho "%s $*" >> "%s/done"\n' "$2" "$work" > "$work/$1/$2"
  chmod +x "$work/$1/$2"
}
stand_in all spd-say
stand_in all systemctl
stand_in sona sona
did() { grep -q -- "$1" "$work/done" 2> /dev/null; }
new() { : > "$work/done"; }

grep -n 'run/current-system\|/nix/var\|/etc/nixos' "$setup"
[ $? = 1 ]; check $? "no folder of NixOS is written into the command"

if [ -n "$as_root" ]; then
  home=$(echo ~root)
  bin=$home/.local/libexec/speech-dispatcher-modules/sd_$module
  new; PATH=$work/all:$work/sona:$PATH "$setup" --console > "$work/out" 2>&1; check $? "set up for the text consoles"
  cat "$work/out"
  [ -x "$bin" ]; check $? "the voice is there for root"
  did "^sona speech-refresh"; check $? "Sona is told"
  did "^systemctl try-restart fenrir.service"; check $? "a running Fenrir starts anew"
  did "^systemctl \(--[a-z]* \)*\(re\)\{0,1\}start "; [ $? = 1 ]; check $? "a Fenrir that somebody closed stays closed"
  new; PATH=$work/all:$PATH "$setup" --console --remove > "$work/out" 2>&1; check $? "removed from the text consoles"
  [ ! -e "$bin" ] && [ ! -e "$home/.local/state/$command-voice-setup" ]; check $? "nothing is left"
  exit $bad
fi

export HOME=$work/home
unset XDG_CONFIG_HOME
mkdir -p "$HOME"
conf=$HOME/.config/speech-dispatcher/modules/$module.conf
bin=$HOME/.local/libexec/speech-dispatcher-modules/sd_$module

new; out=$(PATH=$work/all:$PATH "$setup" 2>&1); check $? "set up where Sona is not"
echo "$out" | grep -q 'AddModule "'; check $? "and says which line to add"
[ -x "$bin" ] && [ -f "$conf" ]; check $? "the voice and its settings are there"
did "^spd-say"; [ $? = 1 ]; check $? "nothing is said aloud when it was started in a terminal"

new; out=$(PATH=$work/all:$work/sona:$PATH "$setup" 2>&1); check $? "set up where Sona is"
did "^sona speech-refresh"; check $? "Sona is told, wherever its command is"

# an updated program is used, wherever it was installed
mkdir -p "$work/place"
printf '#!/bin/sh\necho "the installed one: $*"\n' > "$work/place/sd_$module"
chmod +x "$work/place/sd_$module"
PATH=$work/place:$work/all:$PATH "$setup" > /dev/null 2>&1
[ "$("$bin" --try)" = "the installed one: --try" ]; check $? "the voice follows its updates"
rm -r "$work/place"
"$bin" --voices 2> /dev/null < /dev/null | grep -q .; check $? "and still speaks without that folder"

# the menu entry, which has no terminal to read
menu() { new; (PATH=$1:$pkg/bin:$PATH; export PATH; sh -c "$(sed -n 's/^Exec=//p' "$pkg/share/applications/$command-voice-setup.desktop")") > /dev/null 2>&1; code=$?; }
menu "$work/all:$work/sona"
[ $code = 0 ] && did "^spd-say -o $module .* is ready. Choose it in Sona Manager, Speech"; check $? "the menu entry says that it is ready"
menu "$work/all"
[ $code = 0 ] && did "^spd-say .* is ready" && ! did "Sona Manager"; check $? "and where Sona is not, it doesn't speak of Sona Manager"
echo "echo mine" > "$bin"
menu "$work/all"
[ $code != 0 ] && did "^spd-say .*Nothing was changed"; check $? "it says aloud when another voice of that name is there"
[ "$(cat "$bin")" = "echo mine" ]; check $? "and leaves that alone"
"$setup" --remove > /dev/null 2>&1; [ $? != 0 ] && [ -e "$bin" ]; check $? "and doesn't remove it"
rm -rf "$HOME/.local" "$HOME/.config"
echo "no folder" > "$HOME/.local"
menu "$work/all"
[ $code != 0 ] && did "^spd-say .*could not be added"; check $? "it says aloud when it can't write"
rm "$HOME/.local"

PATH=$work/all:$PATH "$setup" > /dev/null 2>&1
PATH=$work/all:$PATH "$setup" --remove > /dev/null 2>&1; check $? "removed"
[ ! -e "$bin" ] && [ ! -e "$conf" ]; check $? "nothing is left"
PATH=$work/all:$PATH "$setup" > /dev/null 2>&1
echo "# mine" >> "$conf"
PATH=$work/all:$PATH "$setup" --remove > /dev/null 2>&1
[ ! -e "$bin" ] && grep -q "# mine" "$conf"; check $? "settings that the person changed stay"

[ $bad = 0 ] && echo "ok: the setup command" || echo "$bad things are wrong"
exit $bad
