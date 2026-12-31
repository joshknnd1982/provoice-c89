# ProVoice in portable C89

A reimplementation of the First Byte ProVoice 4.3 engine from Monologue for Windows, with an NVDA synthesizer add-on. Phonetics and audio are identical byte for byte to the original.

- Voice and pronunciation dictionary built in
- 8-bit mono, 11025 Hz
- Word positions and extra speed, pitch and inflection control for screen readers
- NVDA add-on for 32-bit and 64-bit NVDA

## Download

Compiled packages are under [Releases](https://github.com/joshknnd1982/provoice-c89/releases). To install the NVDA add-on, open the `.nvda-addon` file while NVDA is running.

## Build

```sh
make
make test
```

The add-on is built on Windows with `nvda\build_addon.bat` and both MinGW-w64 toolchains.

## Documentation

- [Full technical README](https://github.com/joshknnd1982/provoice-c89/blob/main/README.md)
- [NVDA add-on notes](https://github.com/joshknnd1982/provoice-c89/blob/main/nvda/README.md)

## Rights

The built-in voice data, rules and dictionary are First Byte's. Redistributing them needs the right to do so. The code is under the [MIT License](https://github.com/joshknnd1982/provoice-c89/blob/main/LICENSE), which does not cover this data; [NOTICE](https://github.com/joshknnd1982/provoice-c89/blob/main/NOTICE) says more.
