#!/bin/sh
# SPDX-License-Identifier: MIT
# test_server.sh PACKAGE MODULE COMMAND: the package's voice through a real
# Speech Dispatcher and sound server. What is played is recorded and measured.
# Needs speech-dispatcher, spd-say, pulseaudio, parec, pactl and python3.
set -eu
pkg=$(readlink -f "$1") name=$2 command=$3
work=$(mktemp -d)
export HOME=$work/home XDG_RUNTIME_DIR=$work/run XDG_CONFIG_HOME=$work/home/.config
mkdir -p "$HOME" "$XDG_RUNTIME_DIR" "$work/log"
chmod 700 "$XDG_RUNTIME_DIR"
done_() { kill "${sd:-}" "${rec:-}" 2>/dev/null || true; pulseaudio --kill 2>/dev/null || true; rm -rf "$work"; }
trap done_ EXIT

# the setup command puts the engine in the person's own folder, and removes it
"$pkg/bin/$command-voice-setup"
conf=$HOME/.config/speech-dispatcher/modules/$name.conf
bin=$HOME/.local/libexec/speech-dispatcher-modules/sd_$name
test -f "$conf" && test -x "$bin"

pulseaudio --daemonize=yes --exit-idle-time=-1 -n -L "module-null-sink sink_name=test" -L module-native-protocol-unix
pactl set-default-sink test
cat > "$HOME/.config/speech-dispatcher/speechd.conf" <<END
LogLevel 3
AudioOutputMethod "pulse"
AddModule "$name" "$bin" "$conf"
DefaultModule $name
END
speech-dispatcher -s -t 0 -L "$work/log" -c unix_socket -S "$work/sock" &
sd=$!
export SPEECHD_ADDRESS="unix_socket:$work/sock"
i=0; while [ ! -S "$work/sock" ]; do i=$((i + 1)); [ $i -lt 50 ] || { cat "$work"/log/*; exit 1; }; sleep 0.2; done
echo "voices: $(spd-say -o "$name" -L | tail -n +2 | wc -l)"
parec -d test.monitor --format=s16le --rate=22050 --channels=1 > "$work/heard" &
rec=$!
sleep 0.5
spd-say -o "$name" -w "Hello from Sona Linux. This voice is $name."
sleep 0.5
kill $rec
python3 - "$work/heard" <<'END' || { tail -40 "$work"/log/*; exit 1; }
import array, sys
d = open(sys.argv[1], "rb").read()
a = array.array("h", d[:len(d) // 2 * 2])
loud = sum(1 for x in a if abs(x) > 500)
print(f"heard {len(a) / 22050:.1f} s, peak {max(map(abs, a), default=0)}, {loud} loud samples")
sys.exit(0 if loud > 5000 else 1)
END
"$pkg/bin/$command-voice-setup" --remove
test ! -e "$conf" && test ! -e "$bin"
echo "ok: heard through Speech Dispatcher, set up and removed"
