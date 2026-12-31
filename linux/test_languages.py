#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""test_languages.py MODULE: a speech recogniser writes down what the voices
say, a sentence in each language, for a person to compare. Where eSpeak NG is
installed it says the same sentence, because the recogniser itself understands
some languages less well than others. Needs faster-whisper."""
import difflib, re, shutil, subprocess, sys, unicodedata, wave
import numpy as np
from faster_whisper import WhisperModel
from test_module import SENTENCES, Module

NAMES = {"nb": "no", "an": "es"}         # the recogniser's own names, or the nearest language it has
ESPEAK = {"zh": "cmn", "en-GB": "en-gb", "en-US": "en-us", "es-MX": "es-419", "pt-BR": "pt-br", "fr-FR": "fr-fr"}
model = WhisperModel("large-v3-turbo", device="cpu", compute_type="int8", cpu_threads=4)


def plain(s):
    s = unicodedata.normalize("NFKD", s.lower())
    return re.sub(r"[^\w ]", "", "".join(c for c in s if not unicodedata.combining(c)))


def heard(pcm, rate, code):
    """what the recogniser wrote down, and how much of the sentence that is, in percent"""
    # a moment of silence around it: the recogniser misses a word that starts at once
    x = np.pad(np.array(pcm, dtype=np.float32) / 32768, int(rate * .4))
    x = np.interp(np.arange(0, len(x), rate / 16000), np.arange(len(x)), x).astype(np.float32)
    text = " ".join(s.text.strip() for s in model.transcribe(x, language=NAMES.get(code, code), beam_size=1)[0])
    return text, 100 * difflib.SequenceMatcher(None, plain(SENTENCES[code]), plain(text), autojunk=False).ratio()


m = Module(sys.argv[1])
m.ask("INIT")
m.send("AUDIO"); m.reply(); m.send("audio_output_method=server", "."); m.reply()
voices = [v[4:].split("\t") for v in m.ask("LIST VOICES").splitlines() if v.startswith("200-")]
poor = []
for tag in dict.fromkeys(v[1] for v in voices):
    code = tag.split("-")[0].lower()
    m.set(rate=0, pitch=0, volume=100, voice="male1", language=tag, synthesis_voice="NULL")
    r = m.speak(f"<speak>{SENTENCES[code]}</speak>")
    text, share = heard(r["pcm"], r["rate"], code)
    print(f"{tag}: {share:.0f} percent\n  said:  {SENTENCES[code]}\n  heard: {text}", flush=True)
    if shutil.which("espeak-ng"):
        done = subprocess.run(["espeak-ng", "-v", ESPEAK.get(tag, ESPEAK.get(code, code)), "-w", "/tmp/espeak.wav", SENTENCES[code]])
        if done.returncode == 0:
            with wave.open("/tmp/espeak.wav") as w:
                other, their = heard(np.frombuffer(w.readframes(w.getnframes()), np.int16), w.getframerate(), code)
            print(f"  eSpeak NG: {their:.0f} percent: {other}", flush=True)
            if share < 75 and share < their - 20:
                poor.append(tag)
    elif share < 60:
        poor.append(tag)
m.ask("QUIT")
print("much less clear than eSpeak NG: " + ", ".join(poor) if poor else "every language was understood about as well as eSpeak NG's, or better")
sys.exit(1 if poor else 0)
