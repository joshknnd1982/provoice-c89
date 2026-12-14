/*
 * pvdll.c - flat C interface to the ProVoice library for the NVDA driver.
 *
 * Built (with the library sources and its built-in voice and dictionary)
 * into one self-contained provoice.dll for 32-bit and 64-bit NVDA; see
 * build_addon.bat.  All functions use the C calling convention so that the
 * same ctypes.CDLL code loads either build.
 *
 * pvd_speak() speaks one utterance the way the original engine does
 * (sentence splitting, text-to-phonetics, synthesis), converts the 8-bit
 * 11025 Hz output to 16-bit samples with a volume gain, can trim the
 * silence at both ends and shorten long pauses, and reports index
 * marks at the sample position where the word that follows each mark
 * starts.  Marks are tied to the word separators '^' of the phonetic
 * transcription, so indexing does not change the audio at all.
 */
#include <stdlib.h>
#include <string.h>
#include "provoice.h"

#ifdef _WIN32
#define PVD_API __declspec(dllexport)
#else
#define PVD_API
#endif

#define PVD_VERSION 0x0200

/* flags for pvd_speak */
#define PVD_TRIM_LEADING  0x01  /* drop silence before the first sound */
#define PVD_TRIM_TRAILING 0x02  /* drop silence after the last sound */

/* A sample within one step of the 8-bit zero line counts as silence. */
#define IS_SILENT(b) ((b) >= 127 && (b) <= 129)
/* Pause shortening leaves silences up to this long alone (stop
 * consonants and the gaps inside words are shorter). */
#define KEEP_SAMPLES 882        /* 80 ms at 11025 Hz */

/* Receives audio (count > 0 samples, mark = -1) or an index mark
 * (count = 0, samples = NULL, mark = the value given in mark_vals).
 * Return non-zero to stop speaking. */
typedef int (*pvd_callback)(void *user, const short *samples, int count, int mark);

typedef struct {
    PVEngine *e;
    volatile int abort;
} PVD;

#define NO_CARET 0x7FFFFFFFL   /* mark fires when its sentence ends */
#define OUT_SAMPLES 2048

typedef struct {
    long caret;      /* word separator of the current sentence, or NO_CARET */
    int val;
} Mark;

typedef struct {
    PVD *h;
    pvd_callback cb;
    void *user;
    long gain;                  /* 0..256 */
    int trim_lead, trim_trail, pause_pct;
    int sounding;               /* sound has been output */
    int stop;                   /* callback asked to stop */
    /* silence held back until the next sound (or dropped at the end) */
    unsigned char *held;
    unsigned long nheld, heldcap;
    int *qmarks;                /* marks that came during held silence */
    int nq, qcap;
    int nout;                   /* samples waiting in out[] */
    /* marks of the current sentence, in order */
    Mark *marks;
    int nmarks, next;
    /* word separators passed while the current buffer was made */
    unsigned long *ev_off;
    long *ev_caret;
    int nev, evcap;
    short out[OUT_SAMPLES];
} Ctx;

PVD_API int pvd_version(void) { return PVD_VERSION; }
PVD_API int pvd_sample_rate(void) { return 11025; }

PVD_API const char *pvd_error_text(int err)
{
    switch (err) {
    case PV_OK: return "no error";
    case PV_ERR_NOMEM: return "out of memory";
    case PV_ERR_ABORTED: return "aborted";
    case PV_ERR_ARG: return "invalid argument";
    case PV_ERR_ENGINE_FAULT: return "the original engine would have crashed on this sentence";
    case PV_ERR_TOO_LONG: return "sentence too long";
    default: return "error";
    }
}

static int null_audio(void *u, const unsigned char *p, unsigned long n)
{
    (void)u; (void)p; (void)n;
    return 0;
}

PVD_API void *pvd_open(void)
{
    PVD *h = (PVD *)calloc(1, sizeof *h);
    if (!h) return 0;
    h->e = pv_create(0);
    if (!h->e) { free(h); return 0; }
    pv_set_trim(h->e, 1);
    /* The synthesizer starts its first crossfade from a sample value of 0
     * (full negative); one short utterance at open settles it, so the
     * first thing NVDA says does not start with a click. */
    pv_speak(h->e, "a.", null_audio, 0);
    return h;
}

PVD_API void pvd_close(void *hv)
{
    PVD *h = (PVD *)hv;
    if (!h) return;
    pv_destroy(h->e);
    free(h);
}

/* May be called from another thread: stops pvd_speak at the next buffer. */
PVD_API void pvd_abort(void *hv)
{
    PVD *h = (PVD *)hv;
    if (h) h->abort = 1;
}

/* ------------------------------------------------------------------ */

static void out_flush(Ctx *c)
{
    if (c->nout && !c->stop && c->cb(c->user, c->out, c->nout, -1)) c->stop = 1;
    c->nout = 0;
}

static void out_sample(Ctx *c, unsigned char b)
{
    c->out[c->nout++] = (short)(((long)b - 128) * c->gain);
    if (c->nout == OUT_SAMPLES) out_flush(c);
}

static void send_mark_now(Ctx *c, int val)
{
    out_flush(c);
    if (c->stop) return;
    if (c->cb(c->user, 0, 0, val)) c->stop = 1;
}

/* A mark during held silence waits for it: it is reported where the
 * sound resumes, or at the end if no sound follows. */
static void send_mark(Ctx *c, int val)
{
    if (c->nheld == 0) { send_mark_now(c, val); return; }
    if (c->nq == c->qcap) {
        int nc = c->qcap ? c->qcap * 2 : 16;
        int *n = (int *)realloc(c->qmarks, nc * sizeof *n);
        if (!n) { send_mark_now(c, val); return; }
        c->qmarks = n;
        c->qcap = nc;
    }
    c->qmarks[c->nq++] = val;
}

static void send_queued_marks(Ctx *c)
{
    int i;
    for (i = 0; i < c->nq; i++) send_mark_now(c, c->qmarks[i]);
    c->nq = 0;
}

/* Output the held silence (shortened if pauses are shortened), then the
 * marks that came during it.  With keep = 0 the silence is dropped. */
static void release_held(Ctx *c, int keep)
{
    unsigned long n = keep ? c->nheld : 0, i;
    if (n > KEEP_SAMPLES && c->pause_pct < 100)
        n = KEEP_SAMPLES + (n - KEEP_SAMPLES) * (unsigned long)c->pause_pct / 100;
    for (i = 0; i < n && !c->stop; i++) out_sample(c, c->held[i]);
    c->nheld = 0;
    send_queued_marks(c);
}

/* marks tied to a separator at or before caret */
static void marks_upto(Ctx *c, long caret)
{
    while (c->next < c->nmarks && c->marks[c->next].caret <= caret)
        send_mark(c, c->marks[c->next++].val);
}

static void send_pcm(Ctx *c, const unsigned char *p, unsigned long n)
{
    int hold = c->trim_trail || c->pause_pct < 100;
    for (; n && !c->stop; p++, n--) {
        if (IS_SILENT(*p)) {
            if (!c->sounding && c->trim_lead) continue;
            if (hold) {
                if (c->nheld == c->heldcap) {
                    unsigned long nc = c->heldcap ? c->heldcap * 2 : 4096;
                    unsigned char *nb = (unsigned char *)realloc(c->held, nc);
                    if (!nb) { release_held(c, 1); out_sample(c, *p); continue; }
                    c->held = nb;
                    c->heldcap = nc;
                }
                c->held[c->nheld++] = *p;
                continue;
            }
        } else if (c->nheld || c->nq) {
            release_held(c, 1);
        }
        c->sounding = 1;
        out_sample(c, *p);
    }
}

static void on_caret(void *u, unsigned long caret, unsigned long off)
{
    Ctx *c = (Ctx *)u;
    if (c->nev == c->evcap) {
        int nc = c->evcap ? c->evcap * 2 : 32;
        unsigned long *no = (unsigned long *)realloc(c->ev_off, nc * sizeof *no);
        long *ncr;
        if (!no) return;
        c->ev_off = no;
        ncr = (long *)realloc(c->ev_caret, nc * sizeof *ncr);
        if (!ncr) return;
        c->ev_caret = ncr;
        c->evcap = nc;
    }
    c->ev_off[c->nev] = off;
    c->ev_caret[c->nev] = (long)caret;
    c->nev++;
}

static int on_audio(void *u, const unsigned char *pcm, unsigned long n)
{
    Ctx *c = (Ctx *)u;
    unsigned long pos = 0;
    int i;
    for (i = 0; i < c->nev && !c->stop; i++) {
        unsigned long off = c->ev_off[i] < n ? c->ev_off[i] : n;
        if (off > pos) { send_pcm(c, pcm + pos, off - pos); pos = off; }
        marks_upto(c, c->ev_caret[i]);
    }
    c->nev = 0;
    if (pos < n) send_pcm(c, pcm + pos, n - pos);
    return c->stop || c->h->abort;
}

/*
 * Speak text (8-bit, Latin-1; the engine reads ASCII).  rate10 and pitch10
 * are the engine's speed and pitch in tenths of a step (50 = default),
 * inflection 0..200 (50 = original intonation), volume 0..100.
 * pauses 0..100: silences longer than 80 ms inside the text are cut to
 * 80 ms plus this percentage of the rest (100 = unchanged).
 * flags: PVD_TRIM_LEADING / PVD_TRIM_TRAILING drop the silence before the
 * first and after the last sound of the text.
 * mark_offs[i] is the byte offset in text before which index mark
 * mark_vals[i] lies; offsets must be in ascending order.  Every mark is
 * reported exactly once unless speaking is stopped.
 * Returns 0, or PV_ERR_ABORTED if stopped.  Sentences the engine cannot
 * speak are skipped (their marks are still reported).
 */
PVD_API int pvd_speak(void *hv, const char *text, int flags, int rate10, int pitch10,
                      int inflection, int volume, int pauses, pvd_callback cb, void *user,
                      const int *mark_offs, const int *mark_vals, int nmarks)
{
    PVD *h = (PVD *)hv;
    Ctx c;
    char *buf, *s;
    size_t len;
    int mi = 0, rc = PV_OK;
    if (!h || !text || !cb || nmarks < 0 || (nmarks && (!mark_offs || !mark_vals)))
        return PV_ERR_ARG;
    len = strlen(text);
    buf = (char *)malloc(len + 1);
    if (!buf) return PV_ERR_NOMEM;
    memcpy(buf, text, len + 1);

    memset(&c, 0, sizeof c);
    c.h = h;
    c.cb = cb;
    c.user = user;
    if (volume < 0) volume = 0;
    if (volume > 100) volume = 100;
    c.gain = (long)volume * 256 / 100;
    c.trim_lead = (flags & PVD_TRIM_LEADING) != 0;
    c.trim_trail = (flags & PVD_TRIM_TRAILING) != 0;
    if (pauses < 0) pauses = 0;
    c.pause_pct = pauses > 100 ? 100 : pauses;
    c.marks = (Mark *)malloc((nmarks ? nmarks : 1) * sizeof *c.marks);
    if (!c.marks) { free(buf); return PV_ERR_NOMEM; }

    h->abort = 0;
    pv_set_speed_fine(h->e, rate10);
    pv_set_pitch_fine(h->e, pitch10);
    pv_set_inflection(h->e, inflection);
    pv_set_caret_callback(h->e, on_caret, &c);

    for (s = pv_next_sentence(h->e, buf); s && !c.stop && !h->abort; s = pv_next_sentence(h->e, 0)) {
        unsigned long start = (unsigned long)(s - buf);
        unsigned long end = start + (unsigned long)strlen(s);  /* the sentence's terminator */
        PVWordPos *w = 0;
        unsigned nw = 0, wi = 0;
        char *ph;
        int r;
        /* this sentence's marks: those before its terminator */
        c.nmarks = 0;
        c.next = 0;
        c.nev = 0;
        ph = pv_text_to_phonetics_words(h->e, s, &w, &nw);
        while (mi < nmarks && (unsigned long)mark_offs[mi] <= end) {
            unsigned long m = mark_offs[mi] < 0 ? 0 : (unsigned long)mark_offs[mi];
            while (wi < nw && start + w[wi].text_offset < m) wi++;
            c.marks[c.nmarks].caret = (ph && wi < nw && w[wi].caret >= 0) ? w[wi].caret : NO_CARET;
            if (ph && wi < nw && w[wi].caret < 0) c.marks[c.nmarks].caret = -1;
            c.marks[c.nmarks].val = mark_vals[mi];
            c.nmarks++;
            mi++;
        }
        pv_free(w);
        marks_upto(&c, -1);           /* marks before any word */
        if (ph) {
            r = pv_speak_phonetics(h->e, ph, on_audio, &c);
            pv_free(ph);
            if (r == PV_ERR_ABORTED) { rc = r; break; }
        }
        /* separators the synthesizer never reached, and marks after the
         * last word, fire at the end of the sentence */
        marks_upto(&c, NO_CARET);
    }
    if (!c.stop && !h->abort) {
        while (mi < nmarks) send_mark(&c, mark_vals[mi++]);
        release_held(&c, !c.trim_trail);   /* the silence after the last sound */
        out_flush(&c);
    }
    if (c.stop || h->abort) rc = PV_ERR_ABORTED;
    pv_set_caret_callback(h->e, 0, 0);
    free(c.marks);
    free(c.held);
    free(c.qmarks);
    free(c.ev_off);
    free(c.ev_caret);
    free(buf);
    return rc;
}
