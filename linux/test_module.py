#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""test_module.py MODULE: runs a Speech Dispatcher module the way the server
does and checks its answers, its events and that it really makes sound."""
import array, queue, re, subprocess, sys, threading, time

failed = []


def check(what, ok, detail=""):
    print(("ok    " if ok else "FAIL  ") + what + (f"  ({detail})" if detail else ""), flush=True)
    if not ok:
        failed.append(what)


class Module:
    def __init__(self, path):
        self.p = subprocess.Popen([path], stdin=subprocess.PIPE, stdout=subprocess.PIPE)
        self.q = queue.Queue()
        threading.Thread(target=self.read, daemon=True).start()

    def read(self):
        for raw in self.p.stdout:
            self.q.put((time.monotonic(), raw[:-1]))
        self.q.put((time.monotonic(), None))

    def send(self, *lines):
        self.p.stdin.write(("\n".join(lines) + "\n").encode())
        self.p.stdin.flush()

    def reply(self, timeout=60):
        """Lines up to and with the one that ends an answer ("200 OK ...")."""
        got = []
        while True:
            _, line = self.q.get(timeout=timeout)
            if line is None:
                raise SystemExit("FAIL  the module ended")
            got.append(line)
            if re.match(rb"\d\d\d ", line):
                return got

    def ask(self, *lines):
        self.send(*lines)
        return b"\n".join(self.reply()).decode("utf-8", "replace")

    def set(self, **kw):
        self.send("SET")
        a = self.reply()
        self.send(*[f"{k}={v}" for k, v in kw.items()], ".")
        return self.reply()[-1].decode()

    def speak(self, text, kind="SPEAK", stop_after=None, how="STOP"):
        self.send(kind)
        self.reply()
        self.send(*text.split("\n"), ".")
        start = time.monotonic()
        r = {"answer": self.reply()[-1].decode(), "pcm": array.array("h"), "events": [], "marks": [], "rate": 0,
             "first": None, "stop": None}
        if not r["answer"].startswith("200"):
            return r
        sent = None
        while True:
            at, line = self.q.get(timeout=60)
            if line is None:
                raise SystemExit("FAIL  the module ended while speaking")
            if line.startswith(b"705-sample_rate="):
                r["rate"] = int(line.split(b"=")[1])
            elif line.startswith(b"705-AUDIO\0"):
                data = re.sub(rb"\x7d(.)", lambda m: bytes([m.group(1)[0] ^ 0x20]), line[10:], flags=re.S)
                r["pcm"].frombytes(data)
                r["first"] = r["first"] or at - start
                if stop_after is not None and sent is None and len(r["pcm"]) >= stop_after:
                    self.send(how)
                    sent = time.monotonic()
            elif line.startswith(b"700-"):
                r["marks"].append((line[4:].decode(), len(r["pcm"])))
            elif re.match(rb"70[1234] ", line):
                r["events"].append(line.decode())
                if not line.startswith(b"701"):
                    r["stop"] = at - sent if sent else None
                    return r


def loud(pcm):
    return max((abs(x) for x in pcm), default=0)


m = Module(sys.argv[1])
check("starts", "299 OK LOADED" in m.ask("INIT"))
m.send("AUDIO"); m.reply(); m.send("audio_output_method=pulse", ".")
check("refuses to play the sound itself", m.reply()[-1].startswith(b"303"))
m.send("AUDIO"); m.reply(); m.send("audio_output_method=server", ".")
check("gives its sound to the server", m.reply()[-1].startswith(b"203"))
m.send("LOGLEVEL"); m.reply(); m.send("log_level=3", ".")
check("takes a log level", m.reply()[-1].startswith(b"203"))
voices = [v[4:].split("\t") for v in m.ask("LIST VOICES").splitlines() if v.startswith("200-")]
check("lists its voices", voices and all(len(v) == 3 for v in voices), f"{len(voices)}")
check("takes settings", m.set(rate=0, pitch=0, volume=100, voice="male1", language="en-US",
                              synthesis_voice="NULL", punctuation_mode="none", spelling_mode="off",
                              cap_let_recogn="none", pitch_range=0).startswith("203"))

HELLO = "<speak>Hello. This is a test of the voice, on Linux.</speak>"
r = m.speak(HELLO)
secs = len(r["pcm"]) / max(r["rate"], 1)
check("speaks", r["events"] == ["701 BEGIN", "702 END"] and 1.0 < secs < 12, f"{secs:.2f} s at {r['rate']} Hz")
check("can be heard", loud(r["pcm"]) > 2000, f"peak {loud(r['pcm'])}")
check("starts quickly", r["first"] is not None and r["first"] < 0.5, f"{(r['first'] or 0) * 1000:.0f} ms")
again = m.speak(HELLO)
check("says the same again", abs(len(again["pcm"]) - len(r["pcm"])) < r["rate"] / 10)

for rate, name in ((100, "faster"), (-100, "slower")):
    m.set(rate=rate)
    x = len(m.speak(HELLO)["pcm"])
    check(name, x < len(r["pcm"]) * .8 if rate > 0 else x > len(r["pcm"]) * 1.1, f"{x / r['rate']:.2f} s")
m.set(rate=0)
m.set(volume=0)
check("quieter", 0 < loud(m.speak(HELLO)["pcm"]) < loud(r["pcm"]) * .8)
m.set(volume=100)
for pitch in (-100, 100):
    m.set(pitch=pitch)
    x = m.speak(HELLO)
    check(f"pitch {pitch}", loud(x["pcm"]) > 1000 and x["events"][-1] == "702 END")
m.set(pitch=0)

x = m.speak('<speak>One two three.<mark name="a"/> Four five six. <mark name="b&amp;c"/>Seven eight.<mark name="end"/></speak>')
check("marks, in order and in place", [n for n, _ in x["marks"]] == ["a", "b&amp;c", "end"]
      and 0 < x["marks"][0][1] < x["marks"][1][1] < x["marks"][2][1] <= len(x["pcm"]), str(x["marks"]))

LONG = "<speak>" + "This is a long text, which goes on for some time. " * 30 + "</speak>"
x = m.speak(LONG, stop_after=4000)
check("stops at once", x["events"][-1] == "703 STOP" and x["stop"] < 0.3, f"{x['stop'] * 1000:.0f} ms")
x = m.speak(LONG, stop_after=4000, how="PAUSE")
check("pauses", x["events"][-1] == "704 PAUSE" and x["stop"] < 0.3)
check("a stop with nothing to stop says nothing", (m.send("STOP"), m.ask("LIST VOICES"))[1].startswith("200-"))
x = m.speak(HELLO)
check("speaks after a stop", x["events"] == ["701 BEGIN", "702 END"] and len(x["pcm"]) > r["rate"])

for kind, text in (("CHAR", "a"), ("CHAR", "B"), ("CHAR", "7"), ("CHAR", ","), ("CHAR", "space"),
                   ("KEY", "control_a"), ("KEY", "Escape"), ("SOUND_ICON", "message-new")):
    x = m.speak(text, kind)
    check(f"{kind} {text}", loud(x["pcm"]) > 1000 and x["events"][-1] == "702 END", f"{len(x['pcm']) / r['rate']:.2f} s")

for name, text in (("entities, accents and signs", "<speak>Caf\u00e9 &amp; na\u00efve \u2014 \u201cquoted\u201d &lt;tag&gt; \u20ac5 &#233;</speak>"),
                   ("other alphabets and emoji", "<speak>\u041f\u0440\u0438\u0432\u0435\u0442 \u4f60\u597d \U0001f600 done</speak>"),
                   ("numbers", "<speak>In 1997, 3.14 of $1,234,567.89 at 10:45 PM on 12/31/2026.</speak>"),
                   ("engine commands in the text", "<speak>&lt;&lt;P7&gt;&gt; [150r] \\Mrk=1\\ {{pitch 5}} %d %s hello</speak>"),
                   ("a very long word", "<speak>" + "abcdefghij" * 60 + " end.</speak>"),
                   ("only signs", "<speak>... --- !!!</speak>"),
                   ("several lines", "<speak>One line.\nAnother line.\n..And a third.</speak>")):
    x = m.speak(text)
    check(name, x["events"][-1:] == ["702 END"])

for v in voices:
    m.set(synthesis_voice=v[0])
    x = m.speak("<speak>One, two, three.</speak>")
    check(f"voice {v[0]}, {v[1]}", loud(x["pcm"]) > 1000 and x["events"][-1] == "702 END",
          f"{len(x['pcm']) / max(x['rate'], 1):.2f} s")
check("quits", "210 OK QUIT" in m.ask("QUIT") and m.p.wait(10) == 0)
print(f"{len(failed)} failed" if failed else "all passed")
sys.exit(1 if failed else 0)
