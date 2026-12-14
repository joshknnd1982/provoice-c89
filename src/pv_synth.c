/*
 * pv_synth.c - phonetics to PCM (port of FB_NGN.EXE, the "v4.3 SPEECH
 * ENGINE" task).
 *
 * ProVoice is a concatenative demisyllable synthesizer.  The voice
 * database (the original FB_11K8.DLL, built into this library as
 * pv_voice_data.c) holds recorded pitch periods (PCMD resources),
 * an inventory of 8-byte period records (INST) and two phoneme-pair
 * tables (DEMI) that map (phoneme, phoneme) to a run of INST records for
 * the transition and the steady part of a demisyllable.  Synthesis
 * repeats or drops periods to follow a duration target and stretches or
 * shrinks each period to follow a pitch target, with short cross-fades.
 *
 * Bracketed numbers refer to routines in the original code segment.
 */
#include <stdlib.h>
#include <string.h>
#include "pv_internal.h"

#define BUF_SIZE   0x2000   /* waveOut buffer size [1ffa]            */
#define WORK_SIZE  0x800    /* one pitch period, at DS:0fe0 originally */

typedef struct { int val, cnt, step, ofs; } Channel;          /* [1ffc] */
typedef struct { int start, count, step; } PitchSeg;          /* fifo   */

typedef struct {
    int type;           /* [1812] */
    int w[4];           /* [1814] copy of the INST record / payload */
    int pitch;          /* [181c] */
    int dur;            /* [181e] */
    unsigned char b[3]; /* type 3 payload (bytes at [1814]) */
} Frame;

struct PVSynth {
    PVEngine *e;
    /* voice */
    int nph;                        /* [1802] number of phonemes       */
    const unsigned char *tab2;      /* [1804] transition table          */
    const unsigned char *tab3;      /* [1808] steady-state table        */
    const unsigned char *inst;      /* [180c] INST records              */
    unsigned long inst_len;
    unsigned rate;                  /* [2404] */
    int bits;                       /* [2406] */
    unsigned xfade_len;             /* [17e8] */
    int xfade_step;                 /* [17ee] */

    /* phonetic string */
    char *str;                      /* [00f6] preprocessed copy         */
    const char *pos;                /* [17fe] parse position            */
    int ph_cur;                     /* [17fa] */
    int ph_prev;                    /* [1846] (persists)                */
    int at_end;                     /* [17fc] */
    int state;                      /* [1840] */
    int pause;                      /* [1810] */
    long unit;                      /* [1842] index of current INST rec, -1 none */
    int pitch_ofs;                  /* [182c] */
    int speed_fac;                  /* [182a] */
    Frame fr;                       /* [1812] */

    /* intonation */
    PitchSeg *seg; int nseg, segcap, segpos;   /* fifo [00fc] */
    int contour_a;                  /* [1824] */
    int contour_b;                  /* [1826] */
    Channel ch[3];                  /* [1ffc] */

    /* signal */
    unsigned char work[WORK_SIZE + 64];   /* [0fe0] */
    int t_out, t_src;               /* [0f72], [0f74] */
    int last;                       /* [0010] (persists)                */
    int reps;                       /* [17e0] */
    unsigned plen;                  /* [17e2] */
    unsigned ppos;                  /* [17e4] */
    int smooth;                     /* [17e6] */
    int volume;                     /* [0f92] */
    int finished;                   /* [0f8c] */
    int fault;                      /* the original would have crashed */
    unsigned long carets;           /* '^' passed so far (extension)    */
    unsigned out_len;               /* valid bytes in out (extension)   */
    unsigned char out[BUF_SIZE];
};

/* ------------------------------------------------------------------ */
/* 16/32-bit arithmetic helpers                                        */

static long asr32(long v, int n)
{
    return v >= 0 ? v >> n : -((-v - 1) >> n) - 1;
}

static long wrap32(long v)
{
    /* written so that no step overflows when long has only 32 bits */
    unsigned long u = (unsigned long)v & 0xFFFFFFFFUL;
    return (u & 0x80000000UL) ? -(long)(0xFFFFFFFFUL - u) - 1 : (long)u;
}

static long div_trunc(long a, long b)   /* C89 leaves the rounding open */
{
    long q = (a < 0 ? -a : a) / (b < 0 ? -b : b);
    return ((a < 0) != (b < 0)) ? -q : q;
}

static int idiv16(int a, int b) { return (int)S16(div_trunc((long)S16(a), (long)S16(b))); }

static unsigned rd16(const unsigned char *p) { return (unsigned)p[0] | ((unsigned)p[1] << 8); }

/* FRACINTERP (FB_SPCH [605c]): Q15 cross-fade, weight frac on x */
static int frac_interp(int x, int y, int frac)
{
    unsigned long s, t;
    long p1 = (long)S16(frac) * (long)S16(x);
    long p2 = (long)S16(0x7fff - frac) * (long)S16(y);
    s = ((unsigned long)p1 + (unsigned long)p2) & 0xFFFFFFFFUL;
    t = (s << 1) & 0xFFFFFFFFUL;
    if (s & 0x80000000UL) t = (t - 0x8000UL) & 0xFFFFFFFFUL;
    else t = (t + 0x8000UL) & 0xFFFFFFFFUL;
    return (int)S16(t >> 16);
}

/* ------------------------------------------------------------------ */
/* phonetic string                                                     */

/* [24d0] AX -> [AH, IX -> [IH */
static char *preprocess(const char *s)
{
    size_t n = strlen(s), i = 0;
    char *d = (char *)malloc(n * 2 + 2);
    if (!d) return 0;
    while (*s) {
        if (s[0] == 'A' && s[1] == 'X') { d[i++] = '['; d[i++] = 'A'; d[i++] = 'H'; s += 2; }
        else if (s[0] == 'I' && s[1] == 'X') { d[i++] = '['; d[i++] = 'I'; d[i++] = 'H'; s += 2; }
        else d[i++] = *s++;
    }
    d[i] = 0;
    return d;
}

#define CT(c) (pv_ngn_data[0xd0b + SC(c)])   /* MSVC _ctype[] of FB_NGN */

/* [1dbe] optional sign + digits */
static int read_number(const char **pp, int *out)
{
    const char *p = *pp;
    if (!(CT(*p) & 4) && *p != '+' && *p != '-') return 0;
    {
        int neg = 0;
        long v = 0;
        const char *q = p;
        if (*q == '-') { q++; neg = 1; }
        if (*q == '+') q++;
        while (CT(*q) & 4) { v = S16(v * 10 + (SC(*q) - '0')); q++; }
        *out = (int)(neg ? S16(-v) : v);
    }
    if (*p == '+' || *p == '-') p++;
    while (CT(*p) & 4) p++;
    *pp = p;
    return 1;
}

enum { T_PHON = 0, T_MALE = 1, T_FEMALE = 2, T_VOL = 3, T_SPEED = 4, T_NUM = 5,
       T_PITCH = 6, T_PAUSE = 7, T_CLOSE = 8, T_OPEN = 9, T_RISE = 0xa, T_FALL = 0xb,
       T_STRESS1 = 0xc, T_STRESS2 = 0xd, T_UNSTRESS = 0xe, T_BAR = 0xf, T_CARET = 0x10,
       T_END = 0x11, T_UNKNOWN = 0x12 };

/* [1e80] next token of the phonetic string */
static int next_token(const char **pp, int *val)
{
    const char *p = *pp;
    int type = T_PHON, c, c2;
    if (!p || *p == 0) return T_END;
    c = SC(*p++);
    c2 = SC(*p);
#define PAIR(ch, v) if (c2 == (ch)) { *val = (v); p++; } else
    switch (c) {
    case '[': type = T_OPEN; break;
    case ']': type = T_CLOSE; break;
    case '/': type = T_RISE; break;
    case '\\': type = T_FALL; break;
    case '\'': type = T_STRESS1; break;
    case '"': type = T_STRESS2; break;
    case '|': type = T_BAR; break;
    case '^': type = T_CARET; break;
    case 'b': *val = 0x1b; break;
    case 'd': *val = 0x1c; break;
    case 'f': *val = 0x22; break;
    case 'g': *val = 0x1d; break;
    case 'h': *val = 0x26; break;
    case 'k': *val = 0x2c; break;
    case 'l': *val = 0x14; break;
    case 'm': *val = 0x15; break;
    case 'n': *val = 0x16; break;
    case 'p': *val = 0x27; break;
    case 'r': *val = 0x19; break;
    case 's': *val = 0x24; break;
    case 't': *val = 0x29; break;
    case 'v': *val = 0x1e; break;
    case 'w': *val = 0x1a; break;
    case 'y': *val = 0x18; break;
    case 'z': *val = 0x20; break;
    case 'A':
        PAIR('A', 8) PAIR('E', 5) PAIR('H', 6) PAIR('W', 0x10) PAIR('X', 7) PAIR('Y', 0xd)
        type = T_UNKNOWN;
        break;
    case 'D':
        if (CT(c2) & 4) { *val = c2 - '0'; p++; type = T_PAUSE; }
        else PAIR('H', 0x1f) PAIR('X', 0x2b) type = T_UNKNOWN;
        break;
    case 'E':
        PAIR('H', 4) PAIR('M', 0x12) PAIR('N', 0x13) PAIR('R', 0xc) PAIR('Y', 0xe)
        type = T_UNKNOWN;
        break;
    case 'F': type = T_FEMALE; break;
    case 'I':
        PAIR('H', 2) PAIR('X', 2) PAIR('Y', 1)
        type = T_UNKNOWN;
        break;
    case 'K': PAIR('X', 0x2d) type = T_UNKNOWN; break;
    case 'L': PAIR('X', 0x11) type = T_UNKNOWN; break;
    case 'M': type = T_MALE; break;
    case 'N': PAIR('G', 0x17) type = T_UNKNOWN; break;
    case 'O': PAIR('W', 0xb) PAIR('Y', 0xf) type = T_UNKNOWN; break;
    case 'P':
        if (read_number(&p, val)) type = T_PITCH;
        else PAIR('X', 0x28) type = T_UNKNOWN;
        break;
    case 'S':
        if (read_number(&p, val)) type = T_SPEED;
        else PAIR('H', 0x25) type = T_UNKNOWN;
        break;
    case 'T': PAIR('H', 0x23) PAIR('X', 0x2a) type = T_UNKNOWN; break;
    case 'U': PAIR('H', 9) PAIR('W', 0xa) type = T_UNKNOWN; break;
    case 'V':
        if (read_number(&p, val)) type = T_VOL;
        else type = T_UNKNOWN;
        break;
    case 'Z': PAIR('H', 0x21) type = T_UNKNOWN; break;
    case '-':
        if (!(CT(c2) & 4)) { type = T_UNSTRESS; break; }
        /* fall through */
    default:
        p--;
        if (read_number(&p, val)) type = T_NUM;
        else { p++; type = T_UNKNOWN; }
        break;
    }
#undef PAIR
    *pp = p;
    return type;
}

/* [1ad6] next phoneme (stops at a pause or the end) */
static int peek_phoneme(const char **pp)
{
    int v = 0, t;
    for (;;) {
        t = next_token(pp, &v);
        if (t == T_PHON) return v;
        if (t == T_END || t == T_PAUSE) return 0;
    }
}

/* ------------------------------------------------------------------ */
/* unit lookup                                                         */

/* [1620] first INST record of the unit for a phoneme pair, -1 if none */
static long unit_start(PVSynth *s, int a, int b, int table)
{
    const unsigned char *t = table == 2 ? s->tab2 : s->tab3;
    long idx = S16(S16((long)a * s->nph) + b);
    int r = (int)S16(rd16(t + U16(idx * 2)));
    if (r == -1) return -1;
    return (long)U16(r);
}

static const unsigned char *inst_rec(PVSynth *s, long i)
{
    unsigned long off = (unsigned long)i * 8;
    if (off + 8 > s->inst_len) return 0;
    return s->inst + off;
}

/* [169c] number of period records in a unit */
static int unit_len(PVSynth *s, int a, int b, int table)
{
    long i = unit_start(s, a, b, table);
    int n = 1;
    const unsigned char *r;
    if (i < 0) return 0;
    for (;;) {
        r = inst_rec(s, i);
        if (!r || (rd16(r) & 0x100)) return n;
        n++;
        i++;
    }
}

/* ------------------------------------------------------------------ */
/* intonation                                                          */

static void seg_put(PVSynth *s, int start, int count, int step)
{
    if (s->nseg == s->segcap) {
        int nc = s->segcap ? s->segcap * 2 : 64;
        PitchSeg *n = (PitchSeg *)realloc(s->seg, (size_t)nc * sizeof *n);
        if (!n) return;
        s->seg = n;
        s->segcap = nc;
    }
    s->seg[s->nseg].start = start;
    s->seg[s->nseg].count = count;
    s->seg[s->nseg].step = step;
    s->nseg++;
}

/* [16fc] build the pitch contour from the pitch numbers in the string */
static void build_contour(PVSynth *s, const char *p)
{
    int prev_pitch = 50, count = 0, ph = 0, first = 1, done = 0, val = 0, prevph;
    while (!done) {
        int t = next_token(&p, &val);
        switch (t) {
        case T_PHON:
            prevph = ph;
            ph = val;
            if (!first) count = (int)S16(count + unit_len(s, prevph, ph, 2));
            first = 0;
            count = (int)S16(count + unit_len(s, prevph, ph, 3));
            break;
        case T_NUM:
            if (!first) {
                const char *q = p;
                int a, c, d;
                prevph = ph;
                ph = peek_phoneme(&q);
                count = (int)S16(count + unit_len(s, prevph, ph, 2));
                a = (int)S16((long)prev_pitch << 6);
                d = (int)S16((long)S16(val - prev_pitch) << 6);
                c = count > 0 ? idiv16(d, count) : d;
                seg_put(s, a, count, c);
                first = 1;
                count = 0;
            }
            prev_pitch = val;
            break;
        case T_END:
            if (count > 0) seg_put(s, (int)S16((long)prev_pitch << 6), count, 0);
            done = 1;
            break;
        default: break;
        }
    }
    seg_put(s, (int)S16((long)prev_pitch << 6), 1000, 0);
}

/* [18a0] stress / emphasis marks: pitch change a, duration change b */
static void emphasis(PVSynth *s, int a, int b)
{
    const char *q = s->pos;
    int prev = s->ph_prev, n1, n2;
    Channel *c;
    n1 = peek_phoneme(&q);
    n2 = peek_phoneme(&q);
    c = &s->ch[0];
    if (c->cnt == -1) {
        c->step = 0;
        c->val = 0;
        c->cnt = unit_len(s, prev, n1, 2);
    }
    c = &s->ch[1];
    c->ofs = (int)S16(c->ofs + b);
    c->val = 0;
    a = (int)S16((long)a << 6);
    s->ch[2].val = (int)S16(s->ch[2].val + a);
    c->cnt = unit_len(s, prev, n1, 3);
    if (c->cnt > 0) c->step = idiv16(s->ch[2].val, c->cnt);
    c = &s->ch[2];
    c->ofs = (int)S16(c->ofs + b);
    c->cnt = unit_len(s, n1, n2, 2);
    if (c->cnt > 0) c->step = idiv16((int)S16(-c->val), c->cnt);
}

/* [19b0] per period: advance the contours, set pitch and duration */
static void step_contours(PVSynth *s, Frame *f)
{
    Channel *c = &s->ch[0];
    PitchSeg *g;
    if (c->cnt == 0) {
        for (;;) {
            s->ch[0] = s->ch[1];
            s->ch[1] = s->ch[2];
            s->ch[2].cnt = -1;
            s->ch[2].ofs = 0;
            s->ch[2].val = 0;
            if (c->cnt > 0) { s->contour_a = (int)S16(c->val - c->step); break; }
            if (c->cnt < 0) break;
        }
    }
    if (c->cnt > 0) {
        s->contour_a = (int)S16(s->contour_a + c->step);
        c->cnt--;
    }
    /* The original keeps the segments in a FIFO and steps with
     * IncrFifoTail(), which first yields the (zero-filled) slot after the
     * last segment and then NULL.  Running out of segments (a phrase of
     * more than ~1000 periods after its last pitch mark) therefore made
     * the original engine crash with a general protection fault. */
    for (;;) {
        int cnt = s->segpos < s->nseg ? s->seg[s->segpos].count : 0;
        if (cnt != 0) break;
        if (s->segpos >= s->nseg) { s->fault = 1; return; }
        s->segpos++;
        if (s->segpos < s->nseg)
            s->contour_b = (int)S16(s->seg[s->segpos].start - s->seg[s->segpos].step);
        else
            s->contour_b = 0;
    }
    if (s->segpos < s->nseg) {
        g = &s->seg[s->segpos];
        if (g->count > 0) {
            s->contour_b = (int)S16(s->contour_b + g->step);
            g->count--;
        }
    }
    f->pitch = (int)S16(idiv16((int)S16(s->contour_a + s->contour_b), 0x40) + s->pitch_ofs);
    f->dur = (int)S16(s->speed_fac + c->ofs);
    /* extension: inflection scales the contour around its centre, the
     * pitch number 50 (the original's base pitch) */
    if (s->e->inflection != 50) {
        long d = (long)S16(s->contour_a + s->contour_b) - 50L * 0x40;
        d = d * s->e->inflection / 50;
        f->pitch = (int)S16(div_trunc(d + 50L * 0x40, 0x40) + s->pitch_ofs);
    }
}

static void set_rate(PVSynth *s, int v)
{
    v = (int)S16(v - 5);
    s->pitch_ofs = (int)S16(v > 0 ? v * 20 : v * 40);
}

/* [14c0] consume one token; returns a frame type or 0 */
static int consume_token(PVSynth *s)
{
    int val = 0;
    int t = next_token(&s->pos, &val);
    switch (t) {
    case T_PHON:
        s->ph_prev = s->ph_cur;
        s->ph_cur = val;
        s->state = 2;
        break;
    case T_VOL: s->fr.w[0] = val; return 6;
    case T_SPEED: s->speed_fac = (int)S16((long)val * 10); break;
    case T_PITCH: set_rate(s, val); break;
    case T_PAUSE:
        s->ph_prev = s->ph_cur;
        s->ph_cur = 0;
        s->pause = val;
        s->state = 2;
        break;
    case T_CLOSE: emphasis(s, 0, -5); break;
    case T_OPEN: emphasis(s, 0, 5); break;
    case T_RISE: emphasis(s, 15, 0); break;
    case T_FALL: emphasis(s, -15, 0); break;
    case T_STRESS1: emphasis(s, 25, -8); break;
    case T_STRESS2: emphasis(s, 15, -5); break;
    case T_UNSTRESS: emphasis(s, -15, 5); break;
    case T_BAR: return 5;
    case T_CARET: return 4;
    case T_END:
        s->ph_prev = s->ph_cur;
        s->ph_cur = 0;
        s->at_end = 1;
        s->state = 2;
        break;
    default: break;
    }
    return 0;
}

/* [130a] next frame; returns 0 when the utterance is finished */
static Frame *next_frame(PVSynth *s)
{
    long cur = s->unit;
    const unsigned char *r;
    if (cur >= 0) cur++;
    while (cur < 0) {
        switch (s->state) {
        case 1:
            s->fr.type = 3;
            memcpy(s->fr.b, pv_ngn_data + 0x100 + s->ph_cur * 3, 3);
            s->state = 3;
            return &s->fr;
        case 2:
            cur = unit_start(s, s->ph_prev, s->ph_cur, 2);
            s->state = 1;
            break;
        case 3:
            cur = unit_start(s, s->ph_prev, s->ph_cur, 3);
            s->state = s->pause > 0 ? 4 : 5;
            break;
        case 4:
            s->fr.type = 2;
            s->fr.w[0] = s->pause;
            s->fr.w[1] = s->speed_fac;
            s->pause = 0;
            s->state = 5;
            return &s->fr;
        default: {
            int t;
            if (s->at_end) return 0;
            t = consume_token(s);
            if (t) { s->fr.type = t; return &s->fr; }
            break; }
        }
    }
    r = inst_rec(s, cur);
    if (!r) return 0;
    s->fr.type = 1;
    s->fr.w[0] = (int)S16(rd16(r));
    s->fr.w[1] = (int)S16(rd16(r + 2));
    s->fr.w[2] = (int)S16(rd16(r + 4));
    s->fr.w[3] = (int)S16(rd16(r + 6));
    step_contours(s, &s->fr);
    if (s->fault) return 0;
    s->unit = cur;
    if (rd16(r) & 0x100) s->unit = -1;
    return &s->fr;
}

/* ------------------------------------------------------------------ */
/* signal processing                                                   */

/* [0000] scale a duration by the speed factor (25 = unchanged) */
static int scale_dur(int x, int p)
{
    long v = S16(x);
    p = (int)S16(p);
    if (p > 25) v = wrap32(v - asr32(wrap32((long)S16(p - 25) * v), 7));
    else v = wrap32(v + asr32(wrap32((long)S16(25 - p) * v), 7));
    return (int)S16(v);
}

/* [006e] new period length for a pitch target */
static int new_period(int period, int target, int voiced)
{
    long q;
    int r;
    if (S16(target) > 0xb4) target = 0xb4;
    q = div_trunc(wrap32((long)S16(period) * S16(50 - target)), 400);
    r = (int)S16((q & 0xFFFF) << 1);
    if (!voiced && r > 0) r = 0;
    period = (int)S16(period + r);
    if (period >= 0x800) period = 0x800;
    return period;
}

/* [00f2] decide how often to play this period and its new length */
static void plan_period(PVSynth *s, Frame *f, int *reps, int *delta)
{
    int len = f->w[1], np, hi, lo;
    np = new_period(len, f->pitch, (f->w[0] & 0x80) ? 1 : 0);
    *delta = (int)S16(np - len);
    s->t_src = (int)S16(s->t_src + scale_dur(len, f->dur));
    s->t_out = (int)S16(s->t_out + np);
    *reps = 1;
    hi = (int)S16(asr32(np, 1) + s->t_src);
    lo = (int)S16(s->t_src - asr32(np, 1));
    if (!(f->w[0] & 0x2100)) {
        if (s->t_out < lo) { s->t_out = (int)S16(s->t_out + np); (*reps)++; }
        if (s->t_out < lo) { s->t_out = (int)S16(s->t_out + np); (*reps)++; }
        if (s->t_out < lo) { s->t_out = (int)S16(s->t_out + np); (*reps)++; }
        if (s->t_out > hi) { s->t_out = (int)S16(s->t_out - np); (*reps)--; }
    }
    if (s->t_out > 20000) {
        s->t_out = (int)S16(s->t_out - 10000);
        s->t_src = (int)S16(s->t_src - 10000);
    }
}

/* [020c] cross-fade p1 towards p2 */
static void xfade8(unsigned char *p1, const unsigned char *p2, int n)
{
    int step, frac = 0, i;
    if (n == 0) return;
    step = idiv16(0x7fff, n);
    for (i = 0; i < n; i++) {
        p1[i] = (unsigned char)frac_interp(p2[i], p1[i], frac);
        frac = (int)S16(frac + step);
    }
}

/* [0552] stretch or shrink the period in the work buffer */
static unsigned resize_period(PVSynth *s, unsigned len, int delta)
{
    unsigned a = U16(len & 0xfffe);
    unsigned b = U16((len + delta) & 0xfffe);
    unsigned char *w = s->work;
    if (delta < 0) {
        int d = -delta, k;
        if (d > ((int)S16(len) >> 2)) k = (d >> 1) & 0xfffe;
        else k = d & 0xfffe;
        xfade8(w + b - k, w + a - k, k);
    } else if (delta > 0) {
        memset(w + a, w[a - 1], (size_t)delta);
    }
    return U16((len + delta) & 0xfffe);
}

/* [0338] copy part of the period to the output, smoothing its start */
static void emit(PVSynth *s, unsigned char *dst, unsigned start, unsigned n)
{
    unsigned i;
    int frac;
    memcpy(dst, s->work + start, n);
    if (!s->smooth) return;
    if (start == 0) {
        frac = s->xfade_step;
        for (i = 0; i < s->xfade_len && i < n; i++) {
            dst[i] = (unsigned char)frac_interp(dst[i], s->last, frac);
            frac = (int)S16(frac + s->xfade_step);
        }
        if (i < s->xfade_len) return;
    } else if (start < s->xfade_len) {
        frac = (int)S16((long)(start + 1) * s->xfade_step);
        for (i = 0; start < s->xfade_len; start++, i++) {
            dst[i] = (unsigned char)frac_interp(dst[i], s->last, frac);
            frac = (int)S16(frac + s->xfade_step);
        }
    }
    s->last = s->work[s->plen - 1];
}

/* [0c3a] fill one output buffer; returns 1 when a buffer is ready, 0 when
 * the utterance is over, -1 if the original engine would have crashed
 * while filling this buffer (the buffer is then discarded). */
static int fill_buffer(PVSynth *s)
{
    unsigned char *dst = s->out;
    unsigned remaining = BUF_SIZE;
    PVVoice *v = &s->e->voice;
    if (s->finished) return 0;
    s->out_len = BUF_SIZE;
    while (remaining) {
        Frame *f;
        if (s->reps) {
            if (s->ppos) {
                unsigned n = U16(s->plen - s->ppos);
                emit(s, dst, s->ppos, n);
                s->ppos = 0;
                s->reps--;
                remaining = U16(remaining - n);
                dst += n;
            } else if (remaining >= s->plen) {
                emit(s, dst, 0, s->plen);
                remaining = U16(remaining - s->plen);
                dst += s->plen;
                s->reps--;
            } else {
                emit(s, dst, 0, remaining);
                s->ppos = remaining;
                remaining = 0;
            }
            continue;
        }
        f = next_frame(s);
        if (s->fault) return -1;
        if (!f) {
            memset(dst, 0x80, remaining);
            s->out_len = BUF_SIZE - remaining;
            s->finished = 1;
            break;
        }
        switch (f->type) {
        case 1: {
            int idx = f->w[2], delta = 0, reps = 0;
            unsigned off = U16(f->w[3]), len = U16(f->w[1]);
            if (idx >= 0 && idx < v->num_pcm && len <= WORK_SIZE) {
                unsigned long have = v->pcm_len[idx] > off ? v->pcm_len[idx] - off : 0;
                memset(s->work, 0, len);
                memcpy(s->work, v->pcm[idx] + off, have < len ? have : len);
            }
            plan_period(s, f, &reps, &delta);
            s->reps = reps;
            s->plen = resize_period(s, len, delta);
            s->ppos = 0;
            s->smooth = (f->w[0] & 0x80) ? 1 : 0;
            break; }
        case 2:
            s->plen = U16(scale_dur(0x400, f->w[1]));
            s->smooth = 1;
            s->ppos = 0;
            s->reps = (int)S16((long)(s->rate / s->plen) * f->w[0]);
            s->plen = U16(s->plen / 4);
            if (s->plen > 0x800) s->plen = 0x800;
            memset(s->work, 0x80, s->plen);
            break;
        case 6:
            s->volume = f->w[0];
            if (s->volume > 9) s->volume = 9;
            break;
        case 4:    /* word separator '^' (sync event, no audio) */
            if (s->e->caret_cb)
                s->e->caret_cb(s->e->caret_user, s->carets, (unsigned long)(BUF_SIZE - remaining));
            s->carets++;
            break;
        default:   /* 3,5: mouth-shape / sync events, no audio */
            break;
        }
    }
    /* software volume: only when the output device has no volume control */
    if (s->e->soft_volume && s->volume != 5 && s->volume >= 0) {
        const unsigned char *tab = pv_ngn_data + rd16(pv_ngn_data + 0xc6e + s->volume * 2);
        unsigned i;
        for (i = 0; i < BUF_SIZE; i++) s->out[i] = tab[s->out[i]];
    }
    return 1;
}

/* ------------------------------------------------------------------ */

PVSynth *pv_synth_new(PVEngine *e)
{
    PVSynth *s = (PVSynth *)calloc(1, sizeof *s);
    const unsigned char *demi = e->voice.demi;
    if (!s) return 0;
    s->e = e;
    if (e->voice.demi_len < 12) { free(s); return 0; }
    s->nph = (int)S16(rd16(demi + 2));
    s->rate = rd16(demi + 4);
    s->bits = (int)rd16(demi + 6);
    s->tab2 = demi + 12;
    s->tab3 = s->tab2 + U16((long)s->nph * s->nph * 2);
    if ((unsigned long)(s->tab3 - demi) + (unsigned long)s->nph * s->nph * 2 > e->voice.demi_len ||
        s->bits != 8 || s->rate == 0) { free(s); return 0; }
    if (rd16(demi + 8) < 0xa0) { s->xfade_len = 0xf; s->xfade_step = 0x800; }
    else { s->xfade_len = 0x1f; s->xfade_step = 0x400; }
    s->inst = e->voice.inst;
    s->inst_len = e->voice.inst_len;
    return s;
}

void pv_synth_free(PVSynth *s)
{
    if (!s) return;
    free(s->str);
    free(s->seg);
    free(s);
}

/* [2f4c] + [06c6] + [1b22] start, [0c3a] per buffer, [0b12]/[1cf8] end */
int pv_synth_speak(PVSynth *s, const char *phon, pv_audio_callback cb, void *user)
{
    PVEngine *e = s->e;
    int rc = PV_OK, i;

    /* [06c6] */
    s->volume = e->volume > 9 ? 9 : e->volume;
    s->t_src = 0;
    s->t_out = 0;
    s->reps = 0;
    s->finished = 0;
    s->fault = 0;
    s->carets = 0;

    /* [1b22] */
    set_rate(s, e->pitch);
    s->speed_fac = (int)S16((long)e->speed * 10);
    /* extension: tenth steps (same values as above for whole steps) */
    if (e->fine_pitch) {
        int v = (int)S16(e->pitch10 - 50);
        s->pitch_ofs = (int)S16(v > 0 ? v * 2 : v * 4);
    }
    if (e->fine_speed) s->speed_fac = (int)S16(e->speed10);
    free(s->str);
    s->str = preprocess(phon);
    if (!s->str) return PV_ERR_NOMEM;
    s->pos = s->str;
    s->ph_cur = 0;
    s->state = 5;
    s->at_end = 0;
    s->pause = -1;
    s->unit = -1;
    s->nseg = 0;
    s->segpos = 0;
    build_contour(s, s->pos);
    s->contour_a = 0;
    s->contour_b = (int)S16(s->seg[0].start - s->seg[0].step);
    for (i = 0; i < 3; i++) { s->ch[i].ofs = 0; s->ch[i].step = 0; s->ch[i].val = 0; s->ch[i].cnt = -1; }

    for (;;) {
        int r = fill_buffer(s);
        if (r == 0) break;
        if (r < 0) { rc = PV_ERR_ENGINE_FAULT; break; }
        {
            unsigned n = e->trim ? s->out_len : BUF_SIZE;
            if (n && cb && cb(user, s->out, n)) { rc = PV_ERR_ABORTED; break; }
        }
    }
    if (rc == PV_ERR_ENGINE_FAULT) {
        free(s->str);
        s->str = 0;
        return rc;
    }

    /* [1cf8] write the (possibly changed) settings back */
    e->pitch = s->pitch_ofs > 0 ? idiv16(s->pitch_ofs, 20) + 5 : idiv16(s->pitch_ofs, 40) + 5;
    e->speed = idiv16(s->speed_fac, 10);
    /* extension: the same in tenths (exact for tenth-step settings) */
    e->pitch10 = s->pitch_ofs > 0 ? s->pitch_ofs / 2 + 50 : -((-s->pitch_ofs) / 4) + 50;
    e->speed10 = s->speed_fac;
    if (e->fine_pitch && e->pitch10 % 10 == 0) e->fine_pitch = 0;
    if (e->fine_speed && e->speed10 % 10 == 0) e->fine_speed = 0;
    e->volume = s->volume;
    free(s->str);
    s->str = 0;
    return rc;
}
