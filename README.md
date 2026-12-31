# ProVoice — a portable C89 re-implementation of the FirstByte ProVoice v4.3 TTS engine

This library re-implements the speech engine shipped with *Monologue for Windows*
(First Byte, 1993): the text-to-phonetics front end of `FB_SPCH.DLL` and the
"v4.3 SPEECH ENGINE" synthesizer task `FB_NGN.EXE`. The original voice
database (`FB_11K8.DLL`) and default dictionary (`FB_DEFLT.DIC`) are **built into
the library**, so it needs no external files. It produces **byte-for-byte the
same output as the original engine**:

* the same phonetic strings from `TextToPhonetics`, and
* the same 8-bit unsigned mono PCM at 11 025 Hz. This is the exact sequence of
  8 192-byte buffers the original handed to `waveOutWrite`, including the
  final buffer padded with silence (0x80).

It is plain ISO C89 with no dependencies beyond the standard library. It has no
global state, does not depend on endianness, and builds warning-free with
`-std=c89 -pedantic -Wall -Wextra`. It also compiles as C++. The built-in data
(about 490 KB) is split into arrays of at most 31 KB each, within the
32,767-byte object size that C89 guarantees. The static library is about
560 KB.

## Building

```sh
make                       # libprovoice.a, pvsay (example), check_vectors (self test)
make test                  # compare against checksums of the original engine's output
./pvsay -o hello.wav "Hello, world."
```

Or add `src/*.c` and `include/provoice.h` to your own project.

## Usage

```c
#include "provoice.h"

static int on_audio(void *user, const unsigned char *pcm, unsigned long n)
{
    fwrite(pcm, 1, n, (FILE *)user);      /* 8-bit unsigned, mono, 11025 Hz */
    return 0;                             /* non-zero aborts */
}

int err;
PVEngine *e = pv_create(&err);     /* built-in voice and dictionary */
pv_speak(e, "The price was $49.95 on 12/25/93.", on_audio, stdout);
pv_destroy(e);
```

Lower-level calls mirror the original API, and `pv_speak` is exactly this loop
(the one Monologue used):

```c
char *s, *ph;
for (s = pv_next_sentence(e, text); s; s = pv_next_sentence(e, NULL)) {
    ph = pv_text_to_phonetics(e, s);      /* e.g. "50^h-EHl'OW30^w'ERLXd00D2" */
    pv_speak_phonetics(e, ph, on_audio, user);
    pv_free(ph);
}
```

`pv_create` loads the built-in FB_DEFLT.DIC, as `OpenSpeech` did. To use a
different exception dictionary in the same format (for example one edited with
Monologue's DICTMGR), call `pv_load_dictionary` or `pv_load_dictionary_file`.
`pv_load_default_dictionary` restores the built-in one.

`pv_set_pitch`, `pv_set_speed` and `pv_set_volume` take the original 0–9
scale; the defaults are 5, 5 and −1, as in `OpenSpeech`. Monologue's defaults
(pitch 5, speed 5, volume 5) give identical PCM. You can also embed control
sequences in the text: `<<S9 fast>>`, `<<P2 low>>`, `<<V3 quiet>>`, and
`<<~h'EHl-OW>>` for raw phonetics.

## Extensions for screen readers

These calls are not in the original engine. Left at their defaults they change
nothing, so the output stays byte-identical. The NVDA add-on in `nvda/` uses
all of them.

* `pv_set_pitch_fine`, `pv_set_speed_fine` take pitch and speed in tenths of a
  step (50 = 5, the default), for smooth sliders. Whole steps sound exactly
  like `pv_set_pitch`/`pv_set_speed`. Pitch is usable from about 10 to 150 and
  speed from about −30 (slower than the original's slowest) to 110 (above
  about 110 the speed no longer increases). `pv_get_pitch_fine` and
  `pv_get_speed_fine` read the settings back, including changes made by
  embedded `<<P`/`<<S` commands.
* `pv_set_inflection` scales the intonation contour around the base pitch:
  50 is the original, 0 is monotone, 100 doubles the excursions (up to 200).
* `pv_set_trim(e, 1)` delivers the last buffer of each utterance with only its
  valid samples instead of padding it to 8192 bytes with silence.
* `pv_text_to_phonetics_words` returns the same transcription as
  `pv_text_to_phonetics`, plus, for every token of the sentence, its byte offset
  and the index of the word separator `^` that precedes it in the
  transcription.
* `pv_set_caret_callback` reports each `^` as the synthesizer reaches it, with
  its byte position in the buffer that is delivered next.

Together the last two give exact word positions in the audio (for index marks)
without inserting anything into the text, so the audio is unchanged. Across
the 3,468 sentences of the test corpora, intonation never changes the number
of separators, and the synthesizer reports every one it reaches.

## Behaviour that is intentionally preserved

To stay byte-identical the library keeps the original's quirks, including:

* **State that persists across sentences.** It lives in each `PVEngine`, just as
  it lived in the original DLL and task: number/money/quote flags, the
  `<< >>` control stack, the last sample used for cross-fading (initially 0,
  which causes the audible click at the start of the first utterance), the
  previous phoneme, and an uninitialised stack variable in the intonation code
  (see *Assumptions*).
* **Settings written back after every utterance.** A `<<S9` in one sentence
  also speeds up the following sentences, as it did in the original.
* **Volume.** The original changed the sound-card mixer and only scaled the
  samples itself when the card had no volume control. By default the PCM
  therefore doesn't depend on the volume. Call `pv_set_software_volume(e, 1)`
  to reproduce the output on a card without volume control.
* **16-bit arithmetic.** Wrap-around and rounding are reproduced exactly, along
  with the original string-buffer side effects (for example the intonation pass
  writing past the string terminator).

## Where the original crashed

Some inputs made the original engine fault (a general protection fault in
Windows 3.1). The library returns an error at exactly that point instead:

| Input | Original | Library |
|---|---|---|
| A phrase so long that more than ~1000 pitch periods follow its last pitch mark (roughly 100+ stressed words with no punctuation) | GP fault in FB_NGN after the buffers already written | Same audio up to that point, then `PV_ERR_ENGINE_FAULT` |
| Phonetic transcription of one sentence over ~60 KB | 16-bit offsets wrap; garbage | `PV_ERR_TOO_LONG` |
| A raw `<<~ … >>` string too long for the output block (≈500+ characters) | Writes past its memory block | `PV_ERR_TOO_LONG` |
| A single word over 240 letters | Overruns its stack frame | Word is cut at 240 letters |

Use `pv_last_error()` after `pv_text_to_phonetics` returns `NULL`.

In some sentences a 16-bit position in the intonation pass wraps below zero
and the original then scanned on through the rest of its data segment. The
library treats the memory past the string as zero there, so nothing changes.
Earlier versions of the library read past their buffer at this point.

## Assumptions (where the original read undefined memory)

* Memory gained by `GlobalReAlloc` is assumed to be zero. This only matters for
  very long sentences.
* An uninitialised local in the intonation routine (the "last punctuation"
  slot) is modelled as holding the value from the previous sentence (initially
  0), or byte 142 of the letter-to-sound buffer after a very long word. This
  matches the reference run of the original binaries. On real Windows 3.1 it
  could in principle differ if KERNEL used more stack than expected.

Not implemented, because they have no effect on the audio: the asynchronous
queue/pause/abort messages, mouth-shape (lip-sync) events, and the waveOut
device handling.

## Portability

The library makes no assumption about the size of `long` beyond the C89
minimum of 32 bits. On Windows `long` has 32 bits even in 64-bit programs;
`tools/check_long32.sh` rebuilds the library with a 32-bit `long` on a host
where it is 64-bit and runs the test vectors under UndefinedBehaviorSanitizer,
so overflow that only exists on such platforms is caught. (Version 1.0 of the
NVDA add-on crashed for exactly this reason: a 32-bit wrap-around helper
overflowed a signed `long`, and GCC's optimiser turned that into heap
corruption.)

## Verification

`verify/` contains a small Win16 environment written for this project: an
80286 interpreter, an NE loader, and the subset of KERNEL/USER/MMSYSTEM the
engine uses. It runs the **original** FB_SPCH.DLL, FB_NGN.EXE and FB_11K8.DLL
unmodified and captures every `waveOutWrite` buffer. All results below were
compared byte for byte against it:

* 3,968 inputs (a hand-written corpus, 3,400 randomly generated texts mixing
  words, numbers, dates, money, punctuation, control sequences and control/8-bit
  characters, and 500 random raw phonetic strings): identical phonetics and
  identical PCM (251 MB).
* Pitch {0, 3, 9} × speed {0, 2, 9} and software volume 0, 1, 4, 5, 7, 9:
  identical.
* Multi-paragraph prose, 8 KB texts, and the crash-cutoff cases: identical.
* AddressSanitizer and UndefinedBehaviorSanitizer: clean on all of the above
  and on hostile inputs.

`tests/vectors.txt` holds CRC-32s of the original engine's output for 295 of
these cases (including parameter variations and a crash cutoff). `make test`
checks the library against them; it needs neither the emulator nor the
original files. All results were re-checked after the data was built in.

Re-running the full comparison needs the original binaries, because the
emulator executes them:

```sh
make verify-tools
export VOICE=/path/to/monologue ORACLE=./oracle PVPHON=./pvphon PVSAY=./pvsay_raw
python3 verify/cmp_pcm.py verify/corpus.txt                 # PCM, one text per line
python3 verify/gen_fuzz.py 1 1000 > fuzz.txt && python3 verify/cmp_pcm.py fuzz.txt
python3 verify/cmp_pcm.py verify/corpus.txt -pitch 9 -speed 0
NOHWVOL=1 python3 verify/cmp_pcm.py verify/corpus.txt -vol 2 -soft
```

## How it works

**Text to phonetics** (`src/pv_text.c`, after FB_SPCH.DLL)

1. Tokenizer: dispatches punctuation, dates (`n/n/nn`), numbers (cardinals,
   ordinals, years `19xx`, money, decimals, digit strings), and words.
2. Words: abbreviations (Dr., St., Mt., months), then exception-dictionary
   lookup. Pronounceable words go through ~1,800 context-sensitive
   letter-to-sound rules (the `RULE`/`HASH` resources of the voice DLL, NRL
   style); unpronounceable ones are spelled out.
3. Intonation: each phrase gets a declining pitch target per stressed syllable,
   with final rise/fall for `?`, `.`, `;` and `!`. Allophone rules (flapping,
   unaspirated `sp/st/sk`, reduced `the`/`to`) are applied at stress marks.

**Synthesis** (`src/pv_synth.c`, after FB_NGN.EXE)

ProVoice is a concatenative demisyllable synthesizer. `DEMI` maps each pair of
the 46 phonemes to a run of `INST` records for the transition and the steady
part. Each record points at one recorded pitch period in the `PCMD` sample
resources. For every period the engine:

* computes a pitch target (pitch numbers in the phonetic string plus stress
  contours) and a duration factor (speed plus stress);
* decides how many times to play the period, TD-PSOLA style;
* stretches it (pads with the last sample) or shrinks it (cross-fades the end);
* cross-fades its first 15 samples from the previous period's last sample.

The comments in the sources give the offset of the original routine each
function corresponds to, e.g. `[spch 34a4]` or `[0c3a]`.

## Files

```
include/provoice.h        public API
src/pv_text.c             text normalisation, dictionary use, letter-to-sound, intonation
src/pv_synth.c            phonetic parser, prosody, PSOLA-style concatenation
src/pv_dict.c             exception dictionary lookup (FB_DEFLT.DIC format)
src/pv_api.c              public API, sentence splitter
src/pv_voice_data.c       built-in voice database: the INST, DEMI, HASH, RULE and 98 PCMD
                          resources of the original FB_11K8.DLL (generated)
src/pv_dict_data.c        built-in default dictionary: the original FB_DEFLT.DIC (generated)
src/pv_spch_data.c        constant tables from FB_SPCH.DLL's data segment (word lists,
src/pv_ngn_data.c         ... number names, rule lists, volume tables) kept at the
                          original offsets because the code indexes them arithmetically
examples/pvsay.c          text -> WAV command-line tool
tests/check_vectors.c     self test against tests/vectors.txt
tools/check_long32.sh     test with a 32-bit long, as on Windows
tools/embed_data.py       regenerates pv_voice_data.c / pv_dict_data.c from the originals
verify/                   Win16 emulator ("oracle") and comparison scripts
nvda/                     NVDA add-on (see nvda/README.md)
```

## Built-in data

`src/pv_voice_data.c` and `src/pv_dict_data.c` are generated by
`tools/embed_data.py` (`make embed ORIG=/path/to/monologue`). They contain First
Byte's voice recordings, letter-to-sound rules and dictionary, copied unchanged
from `FB_11K8.DLL` and `FB_DEFLT.DIC`. Only the resources the engine uses are
extracted; the rest of the DLL (its code) is not included. Because the library
now contains this data, anyone redistributing it needs the right to distribute
those files.

## Sona Linux and NixOS

ProVoice speaks on [Sona Linux](https://www.sonalinux.com) and NixOS (64-bit PCs) through Speech Dispatcher, so Linda, Orca and Fenrir can use it.

1. From the release named "Sona Linux and NixOS" on the [releases page](https://github.com/joshknnd1982/provoice-c89/releases), download `provoice-speechd-1.0.0-x86_64-linux.nix-closure.xz` and `provoice-speechd-1.0.0-x86_64-linux.store-path.txt`.
2. In a terminal, in the folder with both files:

   ```sh
   xz -dc provoice-speechd-1.0.0-x86_64-linux.nix-closure.xz | sudo nix-store --import
   nix profile add $(cat provoice-speechd-1.0.0-x86_64-linux.store-path.txt)
   provoice-voice-setup
   ```

   Instead of the last command you can use the new menu entry, "Set up the ProVoice voice".

3. Choose the voice in Sona Manager, Speech, or try it: `spd-say -o provoice hello`

`provoice-voice-setup --remove` takes the voice out again.

Fenrir, the screen reader of the text consoles, runs as root and has a Speech Dispatcher of its own. `provoice-voice-setup --console` adds the voice there too; it asks for your password. On NixOS, [nixos-module.nix](nixos-module.nix) adds the voice for everybody on the computer.

Rate, pitch, volume, voice and language are set in the screen reader. The engine's own settings have a command, and a change is heard in the next words spoken:

```sh
provoice-settings                 # lists them, and what they are now
provoice-settings EndPause 100   # changes one
provoice-settings --help          # says the rest
```

To build it yourself instead, in this folder: `nix-build -E 'with import <nixpkgs> { config.allowUnfree = true; }; callPackage ./package.nix { }'`

## License

The code is free software under the [MIT License](LICENSE). The voice data built into it comes from the original program and is not covered by that license; [NOTICE](NOTICE) says more.
