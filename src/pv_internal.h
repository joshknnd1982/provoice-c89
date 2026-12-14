/*
 * pv_internal.h - internal structures of the ProVoice re-implementation.
 *
 * The code in this library is a behavioural re-implementation of the
 * FirstByte ProVoice v4.3 engine (FB_SPCH.DLL, FB_NGN.EXE).  The voice
 * database (FB_11K8.DLL) and the default dictionary (FB_DEFLT.DIC) are
 * built into the library (pv_voice_data.c, pv_dict_data.c).
 * Many routines intentionally reproduce quirks of the original (16-bit
 * integer arithmetic, string-buffer side effects) so that the output is
 * byte-for-byte identical.  Comments of the form "[spch 34a4]" give the
 * offset of the corresponding routine in the original code segment.
 */
#ifndef PV_INTERNAL_H
#define PV_INTERNAL_H

#include <stddef.h>
#include "provoice.h"
#include "pv_tables.h"

/* 16-bit integer helpers.  The original is 16-bit code; these make the
 * wrap-around and sign behaviour explicit and portable. */
#define S16(x) ((long)((((unsigned long)(x)) & 0xFFFFUL) ^ 0x8000UL) - 0x8000L)
#define U16(x) ((unsigned)(((unsigned long)(x)) & 0xFFFFUL))
#define SC(c)  ((int)(((unsigned)(unsigned char)(c)) ^ 0x80u) - 0x80)  /* signed char */

/* ---- voice data: built in, see pv_voice_data.c ---- */
typedef PVVoiceData PVVoice;

/* ---- pronunciation dictionary (FB_DEFLT.DIC) ---- */
typedef struct {
    int stress;
    const char *word;
    const char *phon;
} PVDictEntry;

typedef struct {
    int active;
    unsigned count;
    PVDictEntry *entries;
    char *pool;
    unsigned pool_size;
} PVDict;

/* ---- text-to-phonetics state (globals of FB_SPCH.DLL) ---- */
#define PV_CTL_DEPTH 10
typedef struct {
    /* output buffer, modelled as raw memory (see pv_text.c) */
    char *out;
    unsigned cap;             /* logical capacity (original's policy) */
    unsigned long phys;       /* allocated bytes                          */

    const char *prev_tok;     /* [1106] start of previous token          */
    int err;                  /* error of the last conversion (PV_ERR_*) */
    int overflow;             /* transcription too long or out of memory  */
    int has_lower;            /* [0ffc] word contained lower case        */
    int raw_mode;             /* [110a] inside <<~ ... >>                 */
    int dir;                  /* [1112] context scan direction (+1/-1)   */

    /* persistent flags (never reset between sentences in the original) */
    int cents;                /* [07d2] pending "cents" after a decimal  */
    int digit_mode;           /* [07d4] read digits one at a time        */
    int ordinal;              /* [07d6] ordinal number requested         */
    int minus;                /* [07d8]                                   */
    int plus;                 /* [07da]                                   */
    int dollar;               /* [111a]                                   */
    int quote;                /* [11e8] open/close quote toggle          */
    int ctl_depth;            /* [07d0] depth of << >> control stack     */
    char ctl[PV_CTL_DEPTH][10]; /* [0686] control strings "MB5S5V5("      */
    int base_pitch;           /* [07de]                                   */

    char numbuf[0x2e];        /* [0fa2]                                   */
    char numbuf2[0x2e];       /* [0fd0]                                   */


    /* An uninitialised local of the intonation routine [405c] ("last
     * punctuation") lives in a stack slot that, in the original, keeps
     * the value from the previous call, or byte 142 of the word
     * handler's letter-to-sound buffer if a long word overflowed into it. */
    char stack_last;

    /* word map requested by pv_text_to_phonetics_words() (not part of
     * the original engine; does not influence the output) */
    int want_words;
    PVWordPos *words;
    unsigned nwords, words_cap;
    unsigned long scan_len, scan_carets;
} PVText;

/* ---- engine instance ---- */
typedef struct PVSynth PVSynth;
struct PVEngine {
    PVVoice voice;
    PVDict dict;
    PVText text;
    int speed, pitch, volume;
    /* tenth-step settings (pv_set_pitch_fine/pv_set_speed_fine); used
     * instead of pitch/speed when the matching flag is set */
    int pitch10, speed10, fine_pitch, fine_speed;
    pv_caret_callback caret_cb;
    void *caret_user;
    int inflection;             /* 0..200, 50 = unchanged */
    int trim;                   /* deliver only the valid part of the last buffer */
    int soft_volume;            /* apply volume in software (device without volume control) */
    struct PVSynth *synth;
    const char *next_sentence;  /* [+4a] NextSentence continuation */
};

/* pv_dict.c */
int pv_dict_load(PVDict *d, const unsigned char *data, unsigned long len);
void pv_dict_free(PVDict *d);
const PVDictEntry *pv_dict_find(const PVDict *d, const char *word);

/* pv_text.c */
void pv_text_init(PVText *t);
char *pv_text_convert(PVEngine *e, const char *text);

/* pv_synth.c */
struct PVSynth *pv_synth_new(PVEngine *e);
void pv_synth_free(struct PVSynth *s);
int pv_synth_speak(struct PVSynth *s, const char *phonetics,
                   pv_audio_callback cb, void *user);

#endif
