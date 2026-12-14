# ProVoice NVDA add-on

An NVDA synthesizer driver for the ProVoice library in this repository. It
runs on 32-bit NVDA (2023.1 to 2025.3, Python 3.7 to 3.11) and 64-bit NVDA
(2026.1 and later, Python 3.13): the package contains the engine DLL built for
both, and the driver loads the one that matches NVDA.

## Building

On Windows, with both MinGW-w64 toolchains (MSYS2's `mingw-w64-i686-gcc` and
`mingw-w64-x86_64-gcc`, or WinLibs):

```
nvda\build_addon.bat
```

It compiles `dll\pvdll.c` together with the library sources in `..\src`
(voice and dictionary included) into
`addon\synthDrivers\provoice\lib\x86\provoice.dll` and `...\lib\x64\provoice.dll`,
statically linked so the DLLs need nothing but the system C runtime, then
packages `provoice-<version>.nvda-addon`. The toolchain locations default to
`C:\msys64\mingw32\bin` and `C:\msys64\mingw64\bin`; set `MINGW32` and
`MINGW64` to use others. Packaging uses `tar.exe` (Windows 10 1803 and later).

## Layout

```
build_addon.bat                          builds both DLLs and the package
dll/pvdll.c                              flat C interface used from Python (ctypes)
addon/manifest.ini
addon/doc/en/readme.html                 user documentation (shown by NVDA's add-on store)
addon/synthDrivers/provoice/__init__.py  the driver
addon/synthDrivers/provoice/lib/x86|x64  provoice.dll (created by the build)
test/run.sh                              Linux test harness (see below)
test/fakenvda/                           stand-ins for the NVDA modules the driver uses
test/test_driver.py, test/stress.py
```

## How the driver works

* **Audio** goes through `nvwave.WavePlayer` (mono, 11025 Hz, 16-bit) on
  NVDA's configured output device (`config.conf["audio"]["outputDevice"]`,
  falling back to the older `["speech"]` key). The DLL converts the engine's
  8-bit samples to 16-bit and applies the volume. It drops the silence before
  the first and after the last sound of each utterance (samples within one
  8-bit step of zero count as silence; the engine ends every utterance with a
  600-700 ms pause), and the "Pause length" setting shortens silences longer
  than 80 ms inside the text to 80 ms plus that percentage of the rest. Silence
  is held back until the next sound, so trimming never changes the sound
  itself; an index that falls in a pause is reported where speech resumes, or
  at the end.
* **Speaking** happens on a worker thread, so `speak()` returns at once. All
  text of one `speak()` call is joined into one utterance (split only where
  character mode, a break, or a pitch, rate or volume command needs it), so
  intonation and sentence splitting work as in the original engine.
* **Indexing.** The text is never changed to carry markers. Instead, for each
  sentence the DLL asks the library where each token starts and which word
  separator `^` of the phonetic transcription precedes it
  (`pv_text_to_phonetics_words`); during synthesis the library reports each
  separator with its sample position (`pv_set_caret_callback`). An index is
  reported where the word after it begins; indexes after the last word fire
  when the sentence ends. The driver keeps one audio block back and feeds each
  index as the `onDone` callback of the audio before it, so
  `synthIndexReached` fires when that audio has been played. Every index is
  reported once and in order, even if the engine skips a sentence, so say all
  never stalls. `synthDoneSpeaking` follows `player.idle()`.
* **Cancel** bumps a generation counter (later callbacks from the engine stop
  it), drops queued jobs, sets the DLL's abort flag and stops the player.
  **Pause** maps to `player.pause()`.
* **Parameters.** Rate, pitch and inflection map to the library's tenth-step
  speed and pitch and its inflection scale (see the main README). 50 always
  gives the original engine's defaults, and so its exact sound. Volume is a
  gain in the DLL; pause length is applied in the DLL as described above.
* **Commands:** `IndexCommand`, `CharacterModeCommand` (letters are capitalised
  and spaced, which the engine reads as letter names), `BreakCommand`
  (silence), and `PitchCommand`, `RateCommand`, `VolumeCommand`.
* **Text** is reduced to ASCII (typographic punctuation mapped, accents
  dropped, a few symbols spelled out). Unless "Allow embedded commands" is on,
  `<<` and `>>` are split so text cannot reach the engine's control sequences.

## Testing on Linux

`test/run.sh` builds `pvdll.c` and the library as a shared library named
`provoice.dll`, then runs the real driver against stand-in NVDA modules. The
stand-in `nvwave` records the fed audio and "plays" it at 50 times real time.
It checks:

* say-all indexes in order and at word starts;
* audio unchanged by indexing;
* one utterance per `speak()` call;
* cancel, character mode, breaks, and rate/pitch/volume commands;
* silence trimming (no silence at either end, trimmed audio an exact slice
  of the untrimmed audio) and pause shortening, with indexes still in order;
* Unicode input and embedded commands;
* settings;
* 321 one-word indexes.

`test/stress.py` interleaves hundreds of random speak and cancel calls. Both
also pass with the DLL built under AddressSanitizer.

The Linux harness uses a 64-bit `long`; Windows DLLs have a 32-bit one. Run
`tools/check_long32.sh` from the top directory before building a release to
test the engine under that model as well.
