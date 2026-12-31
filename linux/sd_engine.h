/* SPDX-License-Identifier: MIT
 * sd_engine.h: what an engine's adapter gives the shared Speech Dispatcher
 * module in sd_engine.c. One module program is sd_engine.c, one adapter.c and
 * the engine's own library. */
#ifndef SD_ENGINE_H
#define SD_ENGINE_H

typedef struct {
    const char *name;      /* without tabs or line ends */
    const char *lang;      /* "en-US" */
    const char *variant;   /* or "none" */
    char kind;             /* 'm' man, 'f' woman, 'c' child */
} SdmVoice;

typedef struct {
    int voice;             /* index in sdm_voices() */
    int rate, pitch;       /* 0..100, 50 is the engine's own default */
    int volume;            /* 0..100 */
} SdmParams;

enum { SDM_ASCII, SDM_CP1252, SDM_UTF8 };

/* ---- given by adapter.c ---- */
extern const char *const sdm_name;       /* "winspeech" */
extern const int sdm_charset;            /* what sdm_speak's text is in */
extern const int sdm_max_chunk;          /* longest text for one sdm_speak call; longer
                                            text is cut at sentences. 0: never cut */
extern const int sdm_gap_ms;             /* silence between two such pieces */
const SdmVoice *sdm_voices(int *count);
int sdm_open(const char *datadir, char *err, int errsize);   /* 0, or -1 with err */
int sdm_rate(void);                      /* samples a second */
/* Speak text (no control characters). The mark ids[i] belongs before byte
 * offs[i]; offsets ascend. Sound and marks go to sdm_out. Returns 0, or
 * negative when the engine failed on this text. */
int sdm_speak(const char *text, const SdmParams *p, const int *offs, const int *ids, int n);
void sdm_abort(void);                    /* from another thread; may do nothing */

/* ---- given by sd_engine.c ---- */
/* Samples (count > 0) or a mark (count = 0). Nonzero: stop speaking. The same
 * shape as the callbacks of the engines' own wrappers. */
int sdm_out(void *user, const short *pcm, int count, int mark);
/* For an engine that can't place marks itself: a whole piece of speech, with
 * each mark at the share of the sound that its place in the text has. */
int sdm_out_spread(const short *pcm, long count, int textlen,
                   const int *offs, const int *ids, int n);
#endif
