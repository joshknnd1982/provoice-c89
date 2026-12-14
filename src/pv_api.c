/*
 * pv_api.c - public API.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pv_internal.h"

static int read_file(const char *path, unsigned char **data, unsigned long *len)
{
    FILE *f = fopen(path, "rb");
    long n;
    if (!f) return PV_ERR_IO;
    if (fseek(f, 0, SEEK_END) != 0 || (n = ftell(f)) < 0 || fseek(f, 0, SEEK_SET) != 0) { fclose(f); return PV_ERR_IO; }
    *data = (unsigned char *)malloc((size_t)n + 1);
    if (!*data) { fclose(f); return PV_ERR_NOMEM; }
    if (fread(*data, 1, (size_t)n, f) != (size_t)n) { free(*data); fclose(f); return PV_ERR_IO; }
    fclose(f);
    *len = (unsigned long)n;
    return PV_OK;
}

/* [OpenSpeech] the voice database is built in; like OpenSpeech, which
 * called DictNew("FB_DEFLT.DIC"), the built-in dictionary is loaded too */
PVEngine *pv_create(int *err)
{
    PVEngine *e;
    if (err) *err = PV_OK;
    e = (PVEngine *)calloc(1, sizeof *e);
    if (!e) { if (err) *err = PV_ERR_NOMEM; return 0; }
    e->voice = pv_voice_data;
    pv_text_init(&e->text);
    e->dict.active = 1;
    if (pv_dict_load(&e->dict, pv_dict_bytes, pv_dict_size) == PV_ERR_NOMEM) {
        free(e);
        if (err) *err = PV_ERR_NOMEM;
        return 0;
    }
    e->speed = 5;
    e->pitch = 5;
    e->speed10 = 50;
    e->inflection = 50;
    e->pitch10 = 50;
    e->volume = -1;
    e->synth = pv_synth_new(e);
    if (!e->synth) { pv_dict_free(&e->dict); free(e); if (err) *err = PV_ERR_NOMEM; return 0; }
    return e;
}

void pv_destroy(PVEngine *e)
{
    if (!e) return;
    pv_synth_free(e->synth);
    pv_dict_free(&e->dict);
    free(e->text.out);
    free(e);
}

int pv_load_default_dictionary(PVEngine *e)
{
    return pv_dict_load(&e->dict, pv_dict_bytes, pv_dict_size);
}

int pv_load_dictionary(PVEngine *e, const unsigned char *data, unsigned long len)
{
    return pv_dict_load(&e->dict, data, len);
}

int pv_load_dictionary_file(PVEngine *e, const char *path)
{
    unsigned char *d;
    unsigned long n;
    int r = read_file(path, &d, &n);
    if (r != PV_OK) { pv_dict_free(&e->dict); e->dict.active = 1; return r; }
    r = pv_dict_load(&e->dict, d, n);
    free(d);
    return r;
}

void pv_set_speed(PVEngine *e, int v) { e->speed = v; e->speed10 = v * 10; e->fine_speed = 0; }
void pv_set_pitch(PVEngine *e, int v) { e->pitch = v; e->pitch10 = v * 10; e->fine_pitch = 0; }
void pv_set_speed_fine(PVEngine *e, int v)
{
    if (v % 10 == 0) { pv_set_speed(e, v / 10); return; }
    e->speed10 = v; e->speed = v / 10; e->fine_speed = 1;
}
void pv_set_pitch_fine(PVEngine *e, int v)
{
    if (v % 10 == 0) { pv_set_pitch(e, v / 10); return; }
    e->pitch10 = v; e->pitch = v / 10; e->fine_pitch = 1;
}
int pv_get_pitch_fine(const PVEngine *e) { return e->pitch10; }
int pv_get_speed_fine(const PVEngine *e) { return e->speed10; }
void pv_set_inflection(PVEngine *e, int v) { e->inflection = v < 0 ? 0 : v > 200 ? 200 : v; }
void pv_set_trim(PVEngine *e, int on) { e->trim = on ? 1 : 0; }
void pv_set_caret_callback(PVEngine *e, pv_caret_callback cb, void *user)
{
    e->caret_cb = cb;
    e->caret_user = user;
}

char *pv_text_to_phonetics_words(PVEngine *e, const char *sentence,
                                 PVWordPos **words, unsigned *nwords)
{
    char *r;
    if (words) *words = 0;
    if (nwords) *nwords = 0;
    if (!e || !sentence) return 0;
    e->text.want_words = 1;
    e->text.words = 0;
    e->text.nwords = e->text.words_cap = 0;
    e->text.scan_len = e->text.scan_carets = 0;
    r = pv_text_to_phonetics(e, sentence);
    e->text.want_words = 0;
    if (r && words) { *words = e->text.words; if (nwords) *nwords = e->text.nwords; }
    else free(e->text.words);
    e->text.words = 0;
    return r;
}
void pv_set_volume(PVEngine *e, int v) { e->volume = v; }
int pv_sample_rate(const PVEngine *e) { (void)e; return 11025; }
int pv_bits_per_sample(const PVEngine *e) { (void)e; return 8; }
void pv_free(void *p) { free(p); }

char *pv_text_to_phonetics(PVEngine *e, const char *sentence)
{
    char *r;
    if (!e || !sentence) return 0;
    r = pv_text_convert(e, sentence);
    if (!r && e->text.err == 0) e->text.err = PV_ERR_NOMEM;
    return r;
}

int pv_last_error(const PVEngine *e) { return e ? e->text.err : PV_ERR_ARG; }

/* [5b66] NextSentence */
char *pv_next_sentence(PVEngine *e, char *text)
{
    int period = 0, cap_next = 0, done = 0, leading = 1, paren = 0, quotes = 0, c;
    char *p;
    if (!text) text = (char *)e->next_sentence;
    if (!text) return 0;
    for (p = text; *p; p++) {
        c = SC(*p);
        if (c != '\n' && (c < 0x20 || c > 0x7e)) c = ' ';
        if (leading && c == ' ') continue;
        if (cap_next && (pv_spch_data[0xdab + c] & 3)) { p--; break; }
        leading = 0;
        switch (c) {
        case '\n': if (period) done = 1; break;
        case '.': period = 1; break;
        case ' ':
            if (period && quotes % 2 == 0 && paren == 0) cap_next = 1;
            break;
        case '(': paren++; cap_next = 0; period = 0; break;
        case ')': paren--; cap_next = 0; period = 0; break;
        case '"': quotes++; cap_next = 0; period = 0; break;
        case '!': case '?':
            if (quotes % 2 == 0 && paren == 0) { p++; done = 1; }
            cap_next = 0; period = 0;
            break;
        default: cap_next = 0; period = 0; break;
        }
        if (done) break;
    }
    if (*p == 0) e->next_sentence = 0;
    else { *p = 0; e->next_sentence = p + 1; }
    return text;
}

void pv_set_software_volume(PVEngine *e, int on) { e->soft_volume = on ? 1 : 0; }

int pv_speak_phonetics(PVEngine *e, const char *phonetics, pv_audio_callback cb, void *user)
{
    if (!e || !phonetics) return PV_ERR_ARG;
    return pv_synth_speak(e->synth, phonetics, cb, user);
}

/* SAY-style loop, as Monologue for Windows drives the engine */
int pv_speak(PVEngine *e, const char *text, pv_audio_callback cb, void *user)
{
    char *buf, *s;
    int rc = PV_OK;
    if (!e || !text) return PV_ERR_ARG;
    buf = (char *)malloc(strlen(text) + 1);
    if (!buf) return PV_ERR_NOMEM;
    strcpy(buf, text);
    for (s = pv_next_sentence(e, buf); s; s = pv_next_sentence(e, 0)) {
        char *ph = pv_text_to_phonetics(e, s);
        if (!ph) { rc = e->text.err; break; }
        rc = pv_speak_phonetics(e, ph, cb, user);
        free(ph);
        if (rc != PV_OK) break;
    }
    e->next_sentence = 0;
    free(buf);
    return rc;
}
