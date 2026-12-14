"""Rapid speak/cancel, as when arrowing quickly through a document."""
import os
import random
import sys
import threading
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path[:0] = [os.path.join(HERE, "fakenvda"), os.path.join(HERE, "build")]
import synthDriverHandler as sdh  # noqa: E402
import speech.commands as sc  # noqa: E402
from speech.commands import IndexCommand, CharacterModeCommand, PitchCommand  # noqa: E402
import provoice  # noqa: E402

done = threading.Event()
got = []
sdh.synthDoneSpeaking.register(lambda synth: done.set())
sdh.synthIndexReached.register(lambda synth, index: got.append(index))
s = provoice.SynthDriver()
sc._Prosody.synth = s
rnd = random.Random(1)
words = "alpha bravo 1234 $5.67 Mr. Jones, (quoted) \"text\" e.g. 3/4/1999 ... ! ? <<S9 >> <<~h'EHlOW>>".split()
for n in range(300):
    seq = []
    for k in range(rnd.randint(0, 12)):
        r = rnd.random()
        if r < 0.15:
            seq.append(IndexCommand(rnd.randint(0, 99)))
        elif r < 0.2:
            seq.append(CharacterModeCommand(rnd.random() < 0.5))
        elif r < 0.25:
            seq.append(PitchCommand(offset=rnd.randint(-30, 30)))
        else:
            seq.append(" ".join(rnd.choice(words) for _ in range(rnd.randint(1, 6))))
    s.embeddedCommands = rnd.random() < 0.2
    s.rate = rnd.randint(0, 100)
    s.speak(seq)
    time.sleep(rnd.random() * 0.01)
    if rnd.random() < 0.8:
        s.cancel()
done.clear()
del got[:]
s.speak(["Final sentence.", IndexCommand(42)])
assert done.wait(30), "no done after stress"
assert got == [42], got
s.terminate()
print("STRESS OK")
