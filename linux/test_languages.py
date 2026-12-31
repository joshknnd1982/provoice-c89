#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""test_languages.py MODULE: a speech recogniser writes down what the voices
say, a sentence in each language, for a person to compare. Needs faster-whisper."""
import difflib, re, sys, unicodedata
import numpy as np
from faster_whisper import WhisperModel
from test_module import SENTENCES, Module

NAMES = {"nb": "no", "an": "es"}         # the recogniser's own names, or the nearest language it has
model = WhisperModel("small", device="cpu", compute_type="int8")


def plain(s):
    s = unicodedata.normalize("NFKD", s.lower())
    return re.sub(r"[^\w ]", "", "".join(c for c in s if not unicodedata.combining(c)))


m = Module(sys.argv[1])
m.ask("INIT")
m.send("AUDIO"); m.reply(); m.send("audio_output_method=server", "."); m.reply()
voices = [v[4:].split("\t") for v in m.ask("LIST VOICES").splitlines() if v.startswith("200-")]
for tag in dict.fromkeys(v[1] for v in voices):
    code = tag.split("-")[0].lower()
    m.set(rate=0, pitch=0, volume=100, voice="male1", language=tag, synthesis_voice="NULL")
    r = m.speak(f"<speak>{SENTENCES[code]}</speak>")
    x = np.array(r["pcm"], dtype=np.float32) / 32768
    x = np.interp(np.arange(0, len(x), r["rate"] / 16000), np.arange(len(x)), x).astype(np.float32)
    text = " ".join(s.text.strip() for s in model.transcribe(x, language=NAMES.get(code, code), beam_size=5)[0])
    share = difflib.SequenceMatcher(None, plain(SENTENCES[code]), plain(text)).ratio()
    print(f"{tag}: {share * 100:.0f} percent alike\n  said:  {SENTENCES[code]}\n  heard: {text}", flush=True)
m.ask("QUIT")
