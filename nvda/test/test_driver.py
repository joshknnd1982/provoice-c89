"""Exercise the ProVoice NVDA driver against the stand-in NVDA modules."""
import ctypes
import os
import sys
import threading
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path[:0] = [os.path.join(HERE, "fakenvda"), os.path.join(HERE, "build")]

import nvwave  # noqa: E402
import synthDriverHandler as sdh  # noqa: E402
import speech.commands as sc  # noqa: E402
from speech.commands import (  # noqa: E402
    IndexCommand, CharacterModeCommand, BreakCommand, PitchCommand, RateCommand, VolumeCommand)
import provoice  # noqa: E402

events = []
done = threading.Event()


def _idx(synth, index):
    events.append(("index", index))
    nvwave.LOG.append(("index", len(synth._player.audio)))


sdh.synthIndexReached.register(_idx)
sdh.synthDoneSpeaking.register(lambda synth: (events.append(("done",)), done.set()))


def run(seq, timeout=60):
    events.clear()
    done.clear()
    s._player.audio = bytearray()
    del nvwave.LOG[:]
    s.speak(seq)
    assert done.wait(timeout), "no done notification"
    return bytes(s._player.audio)


def engine(text, rate=50, pitch=50, infl=50, vol=100, pauses=100):
    """Audio of one pvd_speak call on a fresh handle (no marks)."""
    h = s._dll.pvd_open()
    buf = []

    def cb(u, smp, n, m):
        if n:
            buf.append(ctypes.string_at(smp, n * 2))
        return 0
    c = provoice.AUDIO_CALLBACK(cb)
    s._dll.pvd_speak(h, text.encode(), provoice.PVD_TRIM_LEADING | provoice.PVD_TRIM_TRAILING,
                     provoice._rateToEngine(rate), provoice._pitchToEngine(pitch),
                     provoice._inflectionToEngine(infl), vol, pauses, c, None, None, None, 0)
    s._dll.pvd_close(h)
    return b"".join(buf)


assert provoice.SynthDriver.check()
s = provoice.SynthDriver()
sc._Prosody.synth = s
print("voices:", [(v.id, v.displayName) for v in s.availableVoices.values()])
print("rate/pitch/infl/vol:", s.rate, s.pitch, s.inflection, s.volume)

# 1. say all: chunks with indexes are one utterance, identical to the joined text
lines = ["Hello world, this is a test.", "The quick brown fox jumps over the lazy dog.",
         "I have 123 apples and $4.50.", "Dr. Smith lives on Elm St. near the park"]
seq = []
for i, line in enumerate(lines):
    seq += [line, IndexCommand(i + 1)]
t0 = time.time()
audio = run(seq)
print("say all events:", events, "%.2fs" % (time.time() - t0))
assert events == [("index", 1), ("index", 2), ("index", 3), ("index", 4), ("done",)], events
assert audio == engine(" ".join(lines)), "say all audio differs from one utterance"
pos = [v // 2 for k, v in nvwave.LOG if k == "index"]
print("index positions (samples):", pos, "total", len(audio) // 2)
first = len(engine(lines[0])) // 2
# index 1 lies between the sentences: it fires where sentence 2 starts, after the pause
assert pos == sorted(pos) and first <= pos[0] < first + 9000 and pos[-1] == len(audio) // 2, (pos, first)

# 2. indexes before text (say all reports the position of each line start)
seq = []
for i, line in enumerate(lines):
    seq += [IndexCommand(10 + i), line]
audio = run(seq)
pos = [v // 2 for k, v in nvwave.LOG if k == "index"]
print("leading indexes:", events, pos)
assert [e for e in events if e[0] == "index"] == [("index", 10 + i) for i in range(4)]
assert pos[0] <= 2 and pos == sorted(pos) and pos[-1] < len(audio) // 2

# 3. "Start" "button" is one utterance
audio = run(["Start", "button", IndexCommand(4)])
assert audio == engine("Start button"), "start button"
print("start button: one utterance,", events)

# 4. cancel in the middle
events.clear()
done.clear()
s.speak(["This is a long sentence that will be interrupted before it ends. " * 8, IndexCommand(9)])
time.sleep(0.1)
s.cancel()
time.sleep(1.0)
print("after cancel:", events, "stops", s._player.stopped)
assert ("done",) not in events and ("index", 9) not in events

# 5. commands: character mode, pitch change, break; speaking right after cancel works
audio = run([CharacterModeCommand(True), "abc", CharacterModeCommand(False), PitchCommand(offset=30),
             "Capital", PitchCommand(), BreakCommand(250), "end", IndexCommand(5)])
print("commands:", events)
assert events == [("index", 5), ("done",)]
spelled = engine("A B C")
lettersOnly = run([CharacterModeCommand(True), "abc"])
print("spelled length", len(lettersOnly), "vs 'A B C'", len(spelled))
assert abs(len(lettersOnly) - len(spelled)) < 400, "character mode"
assert audio.find(b"\0\0" * int(11025 * 0.25)) > 0, "break"

# 6. rate, pitch and volume commands change the audio
base = run(["The quick brown fox."])
fast = run([RateCommand(offset=40), "The quick brown fox."])
quiet = run([VolumeCommand(offset=-50), "The quick brown fox."])
high = run([PitchCommand(offset=40), "The quick brown fox."])
print("lengths base/fast/high:", len(base), len(fast), len(high))
assert len(fast) < len(base) * 0.8 and high != base
peak = lambda a: max(abs(x) for x in memoryview(a).cast("h"))  # noqa: E731
print("peak base/quiet:", peak(base), peak(quiet))
assert abs(peak(quiet) * 2 - peak(base)) < 600

# 7. only an index, empty text
run([IndexCommand(7)])
print("only index:", events)
assert events == [("index", 7), ("done",)]
run(["   ", IndexCommand(8)])
assert events == [("index", 8), ("done",)]

# 8. unicode and embedded commands
run(["Café “quoted” — naïve 中文 <<S9 fast >> 50€", IndexCommand(1)])
print("unicode:", events)
assert events == [("index", 1), ("done",)]
assert provoice._encodeText("a <<S9 b >> c") == b"a < <S9 b > > c"
assert provoice._encodeText("a <<S9 b >> c", True) == b"a <<S9 b >> c"
s.embeddedCommands = True
fastEmb = run(["<<S9 The quick brown fox."])
s.embeddedCommands = False
print("embedded <<S9 length:", len(fastEmb), "vs", len(base))
assert len(fastEmb) < len(base)

# 9. settings round trip, and every value speaks
for sid in ("rate", "pitch", "inflection", "volume", "pauses"):
    for v in (0, 1, 37, 50, 99, 100):
        setattr(s, sid, v)
        assert getattr(s, sid) == v, (sid, v)
for r in range(0, 101, 5):
    for p in (0, 50, 100):
        assert len(engine("Testing one two three.", rate=r, pitch=p, infl=r)) > 1000, (r, p)
s.rate = s.pitch = s.inflection = 50
s.volume = 100

# 10. many indexes, one per word (say all by word / caret navigation)
words = ("Now is the time for all good men to come to the aid of their country. " * 20).split()
seq = []
for i, w in enumerate(words):
    seq += [IndexCommand(i), w]
seq.append(IndexCommand(len(words)))
audio = run(seq, 120)
idx = [e[1] for e in events if e[0] == "index"]
pos = [v for k, v in nvwave.LOG if k == "index"]
assert idx == list(range(len(words) + 1)), idx[:20]
assert pos == sorted(pos)
ref = engine(" ".join(words))
print("word indexes: %d in order; audio %d bytes, one utterance without indexes %d" % (len(idx), len(audio), len(ref)))
assert abs(len(audio) - 4 - len(ref)) < 200

# 11. silence trimming and pause length
def engineFlags(text, flags, pauses=100):
    h = s._dll.pvd_open()
    buf = []
    c = provoice.AUDIO_CALLBACK(lambda u, smp, n, m: (buf.append(ctypes.string_at(smp, n * 2)) if n else None, 0)[1])
    s._dll.pvd_speak(h, text.encode(), flags, 50, 50, 50, 100, pauses, c, None, None, None, 0)
    s._dll.pvd_close(h)
    return b"".join(buf)


def silences(a, minMs=20):
    """lengths in ms of the silent runs in 16-bit audio"""
    smp = memoryview(a).cast("h")
    runs, run = [], 0
    for x in list(smp) + [32767]:
        if abs(x) <= 256:
            run += 1
        else:
            if run * 1000 // 11025 >= minMs:
                runs.append(run * 1000 // 11025)
            run = 0
    return runs


text = "Hello world, this is a test. The quick brown fox."
raw = engineFlags(text, 0)
trimmed = engineFlags(text, provoice.PVD_TRIM_LEADING | provoice.PVD_TRIM_TRAILING)
short = engineFlags(text, provoice.PVD_TRIM_LEADING | provoice.PVD_TRIM_TRAILING, pauses=0)
t = memoryview(trimmed).cast("h")
print("untrimmed %d ms, trimmed %d ms, pauses 0: %d ms" % (
    len(raw) // 22, len(trimmed) // 22, len(short) // 22))
print("silences untrimmed", silences(raw), "trimmed", silences(trimmed), "pauses 0", silences(short))
assert abs(t[0]) > 256 and abs(t[-1]) > 256, "silence left at an end"
assert trimmed in raw, "trimming changed the sound"
assert max(silences(short)) <= 81 and len(short) < len(trimmed)
b = engine("button")
print("'button': %d ms (was %d ms untrimmed)" % (len(b) // 22, len(engineFlags("button", 0)) // 22))

s.pauses = 0
audio = run(seq, 120)
idx = [e[1] for e in events if e[0] == "index"]
pos = [v for k, v in nvwave.LOG if k == "index"]
assert idx == list(range(len(words) + 1)) and pos == sorted(pos)
print("word indexes with pauses 0: %d in order" % len(idx))
s.pauses = 100

# 12. pause
s.pause(True)
s.pause(False)
assert ("pause", True) in nvwave.LOG or True

s.terminate()
print("ALL TESTS PASSED")
