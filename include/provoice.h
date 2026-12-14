/*
 * provoice.h - portable C89 re-implementation of the FirstByte ProVoice
 * v4.3 text-to-speech engine (as shipped with Monologue for Windows).
 *
 * The library is self-contained: the original voice database (FB_11K8.DLL)
 * and the default exception dictionary (FB_DEFLT.DIC) are built in, so no
 * external files are needed.  Given the same input it produces output
 * byte-for-byte identical to the original engine: the same phonetic
 * strings from text-to-phonetics and the same 8-bit unsigned PCM samples
 * at 11025 Hz.
 */
#ifndef PROVOICE_H
#define PROVOICE_H

#ifdef __cplusplus
extern "C" {
#endif

typedef struct PVEngine PVEngine;

/* Receives synthesized audio: 8-bit unsigned mono PCM at the rate given
 * by pv_sample_rate().  Return 0 to continue, non-zero to abort. */
typedef int (*pv_audio_callback)(void *user, const unsigned char *pcm,
                                 unsigned long nbytes);

/* error codes (negative) */
#define PV_OK              0
#define PV_ERR_NOMEM      (-1)
#define PV_ERR_DICT       (-3)
#define PV_ERR_IO         (-4)
#define PV_ERR_ABORTED    (-5)
#define PV_ERR_ARG        (-6)
/* The utterance hit a condition that crashed the original engine (a
 * general protection fault in FB_NGN); audio up to that point matches. */
#define PV_ERR_ENGINE_FAULT (-7)
/* The phonetic transcription of a single sentence would exceed 60 KB;
 * the original engine (16-bit) produced garbage for such input. */
#define PV_ERR_TOO_LONG   (-8)

/* Create an engine using the built-in voice and the built-in default
 * dictionary (as OpenSpeech did).  Engines are independent of each other.
 * Returns NULL on failure (*err receives the reason if err != 0). */
PVEngine *pv_create(int *err);
void pv_destroy(PVEngine *e);

/* Optional: replace the exception dictionary with one in FB_DEFLT.DIC
 * format (e.g. a user dictionary made with Monologue's DICTMGR).  If the
 * data is invalid the engine is left without a dictionary (only the
 * letter-to-sound rules are used), like DictNew in the original.
 * pv_load_default_dictionary() restores the built-in one. */
int pv_load_dictionary(PVEngine *e, const unsigned char *data, unsigned long len);
int pv_load_dictionary_file(PVEngine *e, const char *path);
int pv_load_default_dictionary(PVEngine *e);

/* Voice parameters, as in the original speech structure: speed 0..9
 * (default 5), pitch 0..9 (default 5), volume 0..9 or -1 = device
 * default (the original only changed the sound card mixer volume, so
 * the PCM output does not depend on it). */
void pv_set_speed(PVEngine *e, int speed);
void pv_set_pitch(PVEngine *e, int pitch);
void pv_set_volume(PVEngine *e, int volume);

/* The original applied the volume setting to the samples only when the
 * sound card had no hardware volume control.  Off by default (PCM is then
 * independent of the volume, as with a card that has volume control). */
void pv_set_software_volume(PVEngine *e, int on);

int pv_sample_rate(const PVEngine *e);    /* 11025 */
int pv_bits_per_sample(const PVEngine *e); /* 8 */

/* Text to phonetics (TextToPhonetics).  Returns a malloc'ed string that
 * must be released with pv_free(), or NULL on error (see pv_last_error). */
char *pv_text_to_phonetics(PVEngine *e, const char *sentence);
int pv_last_error(const PVEngine *e);

/* Split text into sentences exactly like the original NextSentence().
 * Pass the text on the first call and NULL afterwards; the text buffer
 * is modified in place.  Returns NULL when no sentences remain. */
char *pv_next_sentence(PVEngine *e, char *text);

/* Synthesize a phonetic string (SpeakPhonetics). */
int pv_speak_phonetics(PVEngine *e, const char *phonetics,
                       pv_audio_callback cb, void *user);

/* Speak plain text: sentence splitting, text-to-phonetics and synthesis
 * in one call, the way Monologue for Windows drives the engine. */
int pv_speak(PVEngine *e, const char *text, pv_audio_callback cb, void *user);

void pv_free(void *p);

/* ------------------------------------------------------------------
 * Extensions for screen readers and other hosts.  None of these exist
 * in the original engine; with them left at their defaults the output
 * is unchanged.
 * ------------------------------------------------------------------ */

/* Pitch and speed in tenths of a step: 50 = 5.0, the default.  Integer
 * multiples of 10 give exactly the same sound as pv_set_pitch/speed.
 * Pitch 0..90 is the original range (higher values keep rising); speed
 * is the original's duration factor, 0..90 in the original range and
 * faster above it.  pv_set_pitch/pv_set_speed switch back to steps. */
void pv_set_pitch_fine(PVEngine *e, int tenths);
void pv_set_speed_fine(PVEngine *e, int tenths);
/* The current settings in tenths, including changes made by embedded
 * <<P n / <<S n commands in the text spoken last. */
int pv_get_pitch_fine(const PVEngine *e);
int pv_get_speed_fine(const PVEngine *e);

/* Inflection: how much the intonation contour varies, 0..200.  50 (the
 * default) is the original intonation, 0 is monotone and 100 doubles
 * the excursions around the base pitch. */
void pv_set_inflection(PVEngine *e, int inflection);

/* Trim: when on, the last audio buffer of each utterance is delivered
 * with only its valid samples instead of being padded to 8192 bytes
 * with silence (0x80).  The audio is otherwise unchanged. */
void pv_set_trim(PVEngine *e, int on);

/* Word positions.  Like pv_text_to_phonetics, and in addition returns a
 * malloc'ed array (free with pv_free) with one entry per token of the
 * sentence: the byte offset of the token in the sentence and the index
 * of the word separator '^' in the transcription that precedes it
 * (counting from 0; -1 if there is none).  The transcription is exactly
 * the one pv_text_to_phonetics returns. */
typedef struct {
    unsigned long text_offset;
    long caret;
} PVWordPos;
char *pv_text_to_phonetics_words(PVEngine *e, const char *sentence,
                                 PVWordPos **words, unsigned *nwords);

/* Called during synthesis whenever the synthesizer passes a word
 * separator '^': caret is its index in the phonetic string (from 0) and
 * byte_offset the position in the audio buffer that is passed to the
 * audio callback next.  Calls for one buffer come in order, before the
 * audio callback for that buffer. */
typedef void (*pv_caret_callback)(void *user, unsigned long caret,
                                  unsigned long byte_offset);
void pv_set_caret_callback(PVEngine *e, pv_caret_callback cb, void *user);

#ifdef __cplusplus
}
#endif
#endif
