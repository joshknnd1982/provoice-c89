# Verification harness

`cpu.c`, `win16.c`, `main.c` form a minimal Win16 environment that runs the
**original** ProVoice binaries (FB_SPCH.DLL, FB_NGN.EXE, FB_TIMER.DLL,
FB_11K8.DLL) unmodified:

* an 80286 real/protected-mode interpreter (no protection checks, except that a
  null-selector access is reported as the GP fault it was on Windows 3.1);
* an NE loader (segments, relocation chains, DLL prolog patching, resources);
* the KERNEL/USER/MMSYSTEM functions the engine uses, with cooperative tasks,
  window messages, virtual-time timers and a waveOut device that captures every
  `waveOutWrite` buffer.

`main.c` drives it like Monologue for Windows: OpenSpeech, then
NextSentence → TextToPhonetics → SpeakPhonetics per sentence, waiting for the
engine's completion message.

```
make oracle pvphon pvsay_raw          # from the top directory
./oracle -d DIR -o out.raw -p phon.txt [-pitch N] [-speed N] [-vol N] "text"
./oracle -n ...                       # phonetics only (no synthesis)
NOHWVOL=1 ./oracle ...                # emulate a sound card without volume control
```

The library under test (`pvphon`, `pvsay_raw`) uses its built-in data and
ignores `-d`; only the oracle reads the original files from `VOICE`.

Comparison scripts (environment: VOICE = directory with the original binaries,
ORACLE, PVPHON, PVSAY):

* `cmp_phon.py FILE`: phonetics, one text per line, sequential
* `cmp_par.py FILE`: the same, in parallel
* `cmp_pcm.py FILE [-pitch N] [-speed N] [-vol N] [-soft]`: PCM, in parallel
* `gen_fuzz.py SEED COUNT`: random test texts
* `gen_vectors.py ORACLE DIR CASES OUT`: regenerates `tests/vectors.txt`
