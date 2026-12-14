/*
 * pvsay - speak text into a WAV file with the ProVoice library.
 *
 *   pvsay [-o out.wav] [-r out.raw] [-p phonetics.txt] [-dict FILE.DIC]
 *         [-pitch N] [-speed N] [-volume N] [-softvol] (TEXT | -f FILE)
 *
 * The voice and the default dictionary are built into the library; -dict
 * replaces the dictionary with another one in FB_DEFLT.DIC format.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "provoice.h"

typedef struct { FILE *wav, *raw; unsigned long bytes; } Out;

static int write_pcm(void *user, const unsigned char *pcm, unsigned long n)
{
    Out *o = (Out *)user;
    if (o->wav) fwrite(pcm, 1, n, o->wav);
    if (o->raw) fwrite(pcm, 1, n, o->raw);
    o->bytes += n;
    return 0;
}

static void put32(FILE *f, unsigned long v) { fputc((int)(v & 255), f); fputc((int)((v >> 8) & 255), f); fputc((int)((v >> 16) & 255), f); fputc((int)((v >> 24) & 255), f); }
static void put16(FILE *f, unsigned v) { fputc((int)(v & 255), f); fputc((int)((v >> 8) & 255), f); }

static void wav_header(FILE *f, unsigned long data, int rate)
{
    fwrite("RIFF", 1, 4, f); put32(f, 36 + data); fwrite("WAVEfmt ", 1, 8, f);
    put32(f, 16); put16(f, 1); put16(f, 1); put32(f, (unsigned long)rate); put32(f, (unsigned long)rate);
    put16(f, 1); put16(f, 8); fwrite("data", 1, 4, f); put32(f, data);
}

static char *read_text(const char *path)
{
    FILE *f = fopen(path, "rb");
    long n;
    char *t;
    if (!f) return 0;
    fseek(f, 0, SEEK_END); n = ftell(f); fseek(f, 0, SEEK_SET);
    t = (char *)malloc((size_t)n + 1);
    if (t) { n = (long)fread(t, 1, (size_t)n, f); t[n] = 0; }
    fclose(f);
    return t;
}

int main(int argc, char **argv)
{
    const char *dict = 0, *wav = "out.wav", *raw = 0, *phon = 0;
    char *text = 0, *s;
    int i, err, rc = 0, pitch = -1, speed = -1, volume = -99, soft = 0;
    FILE *pf = 0;
    Out o;
    PVEngine *e;

    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-dict") && i + 1 < argc) dict = argv[++i];
        else if (!strcmp(argv[i], "-o") && i + 1 < argc) wav = argv[++i];
        else if (!strcmp(argv[i], "-r") && i + 1 < argc) raw = argv[++i];
        else if (!strcmp(argv[i], "-p") && i + 1 < argc) phon = argv[++i];
        else if (!strcmp(argv[i], "-pitch") && i + 1 < argc) pitch = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-speed") && i + 1 < argc) speed = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-volume") && i + 1 < argc) volume = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-softvol")) soft = 1;
        else if (!strcmp(argv[i], "-f") && i + 1 < argc) text = read_text(argv[++i]);
        else text = argv[i];
    }
    if (!text) {
        fprintf(stderr, "usage: pvsay [-o out.wav] [-r out.raw] [-p phon.txt] [-dict FILE.DIC]\n"
                        "             [-pitch N] [-speed N] [-volume N] [-softvol] (TEXT | -f FILE)\n");
        return 2;
    }
    e = pv_create(&err);
    if (!e) { fprintf(stderr, "cannot create engine (error %d)\n", err); return 1; }
    if (dict && pv_load_dictionary_file(e, dict) != PV_OK) fprintf(stderr, "note: cannot use dictionary %s\n", dict);
    if (pitch >= 0) pv_set_pitch(e, pitch);
    if (speed >= 0) pv_set_speed(e, speed);
    if (volume != -99) pv_set_volume(e, volume);
    pv_set_software_volume(e, soft);

    o.bytes = 0;
    o.raw = raw ? fopen(raw, "wb") : 0;
    o.wav = fopen(wav, "wb");
    if (!o.wav) { fprintf(stderr, "cannot write %s\n", wav); return 1; }
    wav_header(o.wav, 0, pv_sample_rate(e));
    if (phon) pf = fopen(phon, "wb");

    text = strcpy((char *)malloc(strlen(text) + 1), text);
    for (s = pv_next_sentence(e, text); s; s = pv_next_sentence(e, 0)) {
        char *ph = pv_text_to_phonetics(e, s);
        if (!ph) { fprintf(stderr, "text-to-phonetics failed (%d)\n", pv_last_error(e)); rc = 1; break; }
        if (pf) fprintf(pf, "%s\n", ph);
        err = pv_speak_phonetics(e, ph, write_pcm, &o);
        pv_free(ph);
        if (err == PV_ERR_ENGINE_FAULT) { fprintf(stderr, "the original engine crashes on this input; output stops here\n"); break; }
    }
    free(text);
    fseek(o.wav, 0, SEEK_SET);
    wav_header(o.wav, o.bytes, pv_sample_rate(e));
    fclose(o.wav);
    if (o.raw) fclose(o.raw);
    if (pf) fclose(pf);
    pv_destroy(e);
    return rc;
}
