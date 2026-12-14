/*
 * pv_text.c - text to phonetics (port of FB_SPCH.DLL TextToPhonetics).
 *
 * Structure of the original:
 *   tokenizer [1db4] -> punctuation [305e] / dates [26ec] / numbers [2966]
 *                    -> words [34a4] (dictionary, letter-to-sound [0ce8])
 *   then intonation [405c] with allophone rules [4c72].
 *
 * The output buffer is treated as raw memory: the original reads and
 * writes past the string terminator in a few places (see intonation()),
 * so every buffer operation reproduces the exact byte movements of the
 * original C runtime calls.
 */
#include <stdlib.h>
#include <string.h>
#include "pv_internal.h"

#define DS(off)  ((const char *)pv_spch_data + (off))

#define PV_WORD_LETTERS 240     /* longest word handled (see say_word)   */
#define PV_WORD_MAX     0x110   /* word buffer: 3 + letters + 2 + 1 + NUL */
#define PV_LTS_MAX      0x800   /* letter-to-sound output                 */
#define CT(c)    (pv_spch_data[0xdab + SC(c)])       /* MSVC _ctype[] */
#define IS_UPPER(c) (CT(c) & 1)
#define IS_LOWER(c) (CT(c) & 2)
#define IS_ALPHA(c) (CT(c) & 3)
#define IS_DIGIT(c) (CT(c) & 4)
#define IS_SPACE(c) (CT(c) & 8)
#define TOUP(c)  (IS_LOWER(c) ? SC(c) - 0x20 : SC(c))

/* letter classes used by the letter-to-sound rules, table at [0010] */
static int lclass(int c)
{
    int i = 0x10 + SC(c);
    return i < 0 ? 0 : pv_spch_data[i];
}

/* ------------------------------------------------------------------ */
/* byte-exact string primitives                                        */

static unsigned slen(const char *s) { unsigned n = 0; while (s[n]) n++; return n; }

/* forward copy including terminator (MSVC _fstrcpy semantics) */
static void scopy(char *d, const char *s)
{
    unsigned n = slen(s) + 1, i;
    for (i = 0; i < n; i++) d[i] = s[i];
}

static void scat(char *d, const char *s) { scopy(d + slen(d), s); }

static int scmp(const char *a, const char *b)
{
    while (*a && *a == *b) { a++; b++; }
    if ((unsigned char)*a == (unsigned char)*b) return 0;
    return (unsigned char)*a < (unsigned char)*b ? -1 : 1;
}

static int sncmp(const char *a, const char *b, unsigned n)
{
    while (n) {
        if (*a != *b) return (unsigned char)*a < (unsigned char)*b ? -1 : 1;
        if (!*a) return 0;
        a++; b++; n--;
    }
    return 0;
}

/* strchr that, like the CRT, matches the terminator when c == 0 */
static int in_set(const char *set, int c)
{
    for (;;) {
        if (SC(*set) == c) return 1;
        if (!*set) return 0;
        set++;
    }
}

static void ascii_upper(char *s) { for (; *s; s++) if (*s >= 'a' && *s <= 'z') *s -= 0x20; }

/* ------------------------------------------------------------------ */
/* output buffer                                                       */

/* The original keeps the output in one 16-bit segment: past 64 KB its
 * string functions wrap around and the result is garbage.  Sentences whose
 * transcription would exceed PV_OUT_LIMIT are rejected instead. */
#define PV_OUT_LIMIT 0xF000u

/* t->cap is the logical capacity, which only mirrors when the original
 * reallocated.  The physical allocation (t->phys) is always large enough;
 * the original could overrun its block on very long appends. */
static int out_ensure(PVText *t, unsigned long need)
{
    char *n;
    unsigned long want;
    if (need <= t->phys) return 1;
    want = need * 2 + 0x400;
    n = (char *)realloc(t->out, (size_t)want);
    if (!n) { t->overflow = 1; return 0; }
    memset(n + t->phys, 0, (size_t)(want - t->phys));
    t->out = n;
    t->phys = want;
    return 1;
}

static int out_reserve(PVText *t, unsigned cap)
{
    if (cap <= t->cap) return 1;
    if (!out_ensure(t, (unsigned long)cap * 2 + 0x400)) return 0;
    t->cap = cap;
    return 1;
}

/* [3cf4] append to output, growing by 0x800 when less than 0x200 free */
static void out_append(PVText *t, const char *s)
{
    unsigned len = slen(t->out), ls = slen(s);
    if (t->overflow) return;
    if ((unsigned long)len + ls >= PV_OUT_LIMIT) { t->overflow = 1; return; }
    if (len > 0 && S16(t->cap - len) < 0x200)
        if (!out_reserve(t, t->cap + 0x800)) return;
    /* an append that does not fit the original's block overran it (a
     * general protection fault); only raw <<~ ... >> text can do this */
    if ((unsigned long)len + ls + 1 > t->cap) { t->overflow = 1; return; }
    if (!out_ensure(t, (unsigned long)len + ls + 0x400)) return;
    scat(t->out, s);
}

/* [20e2] delete n chars at position i */
static void str_delete(char *s, unsigned i, unsigned n) { scopy(s + i, s + i + n); }

/* [2120] insert ins into s at pos (moves an even number of bytes) */
static void str_insert(const char *ins, char *s, unsigned pos)
{
    unsigned n = U16(slen(s) + 1 - pos), li = slen(ins), i;
    if (n % 2) n++;
    memmove(s + pos + li, s + pos, n);
    for (i = 0; i < li; i++) s[pos + i] = ins[i];
}

/* MDATOI: 16-bit atoi */
static int md_atoi(const char *s)
{
    int neg = 0;
    long v = 0;
    if (*s == '-') { s++; neg = 1; }
    if (*s == '+') s++;
    while (IS_DIGIT(*s)) { v = S16(v * 10 + (SC(*s) - '0')); s++; }
    return (int)(neg ? S16(-v) : v);
}

/* ------------------------------------------------------------------ */
/* numbers                                                             */

/* [2520] speak 0..999 followed by a scale word (1 = none, 2 = thousand,
 * 3.. = million, billion, ...).  ordinal flag in t->ordinal. */
static void say_hundreds(PVText *t, int n, int scale)
{
    if (n == 0) {
        if (t->ordinal) out_append(t, DS(0x414));
        else out_append(t, DS(0x468));
    }
    if (n > 99) {
        out_append(t, DS(0x468 + (n / 100) * 0x11));
        out_append(t, DS(0x83a));
        n %= 100;
    }
    if (n > 20) {
        out_append(t, DS(0x5bc + (n / 10 - 2) * 0xe));
        n %= 10;
    }
    if (n > 0) {
        if (t->ordinal && scale == 1) {
            if (n < 6) out_append(t, DS(0x414 + n * 0xe));
            else {
                unsigned len;
                out_append(t, DS(0x468 + n * 0x11));
                len = slen(t->out);
                t->out[len - 2] = 0;
                out_append(t, DS(0x849));
            }
        } else out_append(t, DS(0x468 + n * 0x11));
    }
    switch (scale) {
    case 1: break;
    case 2: out_append(t, DS(0x84e)); break;
    default:
        out_append(t, DS(0x62c + (scale - 3) * 9));
        out_append(t, DS(0x85a));
        break;
    }
}

/* [2396] does the text look like a date (n/n/nn ...) ? */
static int looks_like_date(const char *p)
{
    char pat[0x12];
    int i = 0;
    for (; *p; p++, i++) {
        if (i == 11) return 0;
        if (IS_DIGIT(*p)) pat[i] = 'N';
        else if (*p && in_set(DS(0x30c), SC(*p))) pat[i] = 'S';
        else break;
    }
    pat[i] = 0;
    return strstr(pat, DS(0x81a)) || strstr(pat, DS(0x821)) ||
           strstr(pat, DS(0x829)) || strstr(pat, DS(0x831));
}

/* read up to 4 digits into buf */
static const char *read_digits(const char *p, char *buf, int *count)
{
    int i;
    for (i = 0; i < 4; i++, p++) {
        if (!IS_DIGIT(*p)) break;
        buf[i] = *p;
    }
    buf[i] = 0;
    *count = i;
    return p;
}

/* [26ec] dates: month/day/year */
static const char *say_date(PVText *t, const char *p)
{
    char frame[16], *buf = frame + 2;   /* buf[-2..-1] exist as in the original stack frame */
    int n, month, day, century, year;
    char save;

    memset(frame, 0, sizeof frame);
    p = read_digits(p, buf, &n);
    month = md_atoi(buf);
    if (*p) p++;
    p = read_digits(p, buf, &n);
    day = md_atoi(buf);
    if (*p) p++;
    p = read_digits(p, buf, &n);
    save = buf[n - 2];
    buf[n - 2] = 0;
    century = md_atoi(buf);
    if (century == 0) century = 19;
    buf[n - 2] = save;
    year = md_atoi(buf + n - 2);
    if (month > 0 && month < 13 && day > 0 && day < 32) {
        out_append(t, DS(0x6ea + (month - 1) * 0x13));
        t->ordinal = 1;
        say_hundreds(t, day, 1);
        t->ordinal = 0;
        say_hundreds(t, century, 1);
        say_hundreds(t, year, 1);
    }
    return p;
}

/* [2966] numbers, money, ordinals */
static const char *say_number(PVText *t, const char *p)
{
    int all_zero = 1, comma = 0, nothing_said = 1, singular = 1;
    int n = 0, i, v = 0, scale, c0, c1;

    while (U16(n) < 0x24) {
        if (*p == ',') {
            if (IS_DIGIT(p[1]) && IS_DIGIT(p[2]) && IS_DIGIT(p[3])) comma = 1;
            else break;
        } else if (IS_DIGIT(*p)) {
            t->numbuf[n++] = *p;
        } else break;
        p++;
    }
    t->numbuf[n] = 0;

    if (t->minus) { out_append(t, DS(0x866)); t->minus = 0; }
    if (t->plus) { out_append(t, DS(0x871)); t->plus = 0; }
    if (t->cents) {
        if (scmp(t->numbuf, DS(0x87a)) == 0) { t->cents = 0; return p; }
        out_append(t, DS(0x87d));
    }
    if (t->digit_mode) {
        for (i = 0; i < n; i++) say_hundreds(t, SC(t->numbuf[i]) - '0', 1);
        t->digit_mode = 0;
        nothing_said = 0;
        singular = 0;
        goto money;
    }
    c0 = TOUP(p[0]);
    c1 = TOUP(p[1]);
    t->ordinal = (c0 == 'R' && c1 == 'D') || (c0 == 'S' && c1 == 'T') ||
                 (c0 == 'T' && c1 == 'H') || (c0 == 'N' && c1 == 'D');
    if (t->ordinal) p += 2;
    if (!t->ordinal && !t->dollar && !comma) {
        if (n == 4 && t->numbuf[0] == '1' && t->numbuf[1] == '9') {
            char save = t->numbuf[2];
            t->numbuf[2] = 0;
            say_hundreds(t, md_atoi(t->numbuf), 1);
            t->numbuf[2] = save;
            say_hundreds(t, md_atoi(t->numbuf + 2), 1);
            return p;
        }
        if (t->numbuf[0] == '0') {
            for (i = 0; i < n; i++) say_hundreds(t, SC(t->numbuf[i]) - '0', 1);
            return p;
        }
    }
    memset(t->numbuf2, 0, 0x24);
    scopy(t->numbuf2, t->numbuf);
    while (slen(t->numbuf2) < 0x24) str_insert(DS(0x884), t->numbuf2, 0);
    scale = 12;
    for (i = 0; i < 0x24; i += 3) {
        int j;
        for (j = 0; j < 3; j++) t->numbuf[j] = t->numbuf2[i + j];
        t->numbuf[3] = 0;
        v = md_atoi(t->numbuf);
        if (v > 0) {
            all_zero = 0;
            say_hundreds(t, v, scale);
            nothing_said = 0;
        }
        if (v > 1) singular = 0;
        scale--;
    }
    if (all_zero == 1) say_hundreds(t, 0, 1);
    else if (v == 0 && t->ordinal) scopy(t->out + slen(t->out) - 2, DS(0x886));

money:
    if (t->dollar) {
        int decimals = 0;
        if (*p == '.') {
            const char *q = p + 1;
            while (IS_DIGIT(*q++)) decimals++;
        }
        if (!(decimals == 1 || decimals > 2)) {
            if (!nothing_said) out_append(t, DS(0x88b));
            out_append(t, singular ? DS(0x897) : DS(0x893));
            t->dollar = 0;
            if (decimals == 2) t->cents = 1;
        }
    } else if (t->cents) {
        out_append(t, DS(0x89a));
        out_append(t, singular ? DS(0x8a5) : DS(0x8a1));
        t->cents = 0;
    }
    return p;
}

/* ------------------------------------------------------------------ */
/* embedded control sequences  << ... >>                                */

/* [4602] push a voice-control setting */
static const char *ctl_push(PVText *t, const char *p)
{
    char *e;
    int c;
    if (++t->ctl_depth >= PV_CTL_DEPTH) return p;
    scopy(t->ctl[t->ctl_depth], t->ctl[t->ctl_depth - 1]);
    e = t->ctl[t->ctl_depth];
    e[7] = '(';
    c = SC(*p++);
    switch (c) {
    case 'M': case 'm': e[0] = 'M'; break;
    case 'F': case 'f': e[0] = 'F'; break;
    case 'B': case 'b': e[1] = 'B'; break;
    case 'T': case 't': e[1] = 'T'; break;
    case 'S': case 's':
        if (IS_DIGIT(*p)) { e[3] = 'S'; e[4] = *p++; }
        break;
    case 'V': case 'v':
        if (IS_DIGIT(*p)) { e[5] = 'V'; e[6] = *p++; }
        break;
    case 'P': case 'p':
        if (IS_DIGIT(*p)) { e[2] = *p++; e[7] = '('; }
        break;
    default:
        p--;
        if (IS_DIGIT(*p)) { e[2] = *p++; e[7] = '('; }
        break;
    }
    out_append(t, e);
    return p;
}

/* [47ee] pop a voice-control setting */
static void ctl_pop(PVText *t)
{
    if (t->ctl_depth > 0) {
        t->ctl_depth--;
        if (t->ctl_depth < 9) {
            t->ctl[0][7] = ')';
            out_append(t, t->ctl[t->ctl_depth]);
        }
    }
}

/* [483c] raw phonetics <<~ ... >>; returns characters consumed */
static int raw_phonetics(PVText *t, char *p)
{
    char *q;
    int n;
    if (!t->raw_mode) return 0;
    q = p;
    n = 0;
    while (*q) {
        if (*q == '>' && q[1] == '>') { t->raw_mode = 0; break; }
        q++; n++;
    }
    if (*q == 0) {
        out_append(t, DS(0xaab));
        out_append(t, p);
        out_append(t, DS(0xaad));
    } else {
        *q = 0;
        out_append(t, DS(0xaaf));
        out_append(t, p);
        out_append(t, DS(0xab1));
        *q = '>';
        n += 2;
    }
    return n;
}

/* [3f30] is p a sentence-ending punctuation followed by white space? */
static int sentence_end(const char *p)
{
    if (*p == 0) return 1;
    if (!in_set(DS(0x2e4), SC(*p))) return 0;
    for (p++; ; p++) {
        if (*p == 0) return 0;
        if (*p == '\'' || *p == '"') continue;
        return *p == ' ';
    }
}

/* [305e] punctuation */
static char *say_punct(PVText *t, char *p)
{
    char *next = p + 1;
    switch (SC(*p)) {
    case '!': out_append(t, DS(0x9eb)); break;
    case '"':
        if (t->quote) { out_append(t, DS(0x9c2)); t->quote = 0; }
        else { out_append(t, DS(0x9c6)); t->quote = 1; }
        break;
    case '#': out_append(t, DS(0x973)); break;
    case '$': t->dollar = 1; break;
    case '%': out_append(t, DS(0x97e)); break;
    case '&': out_append(t, DS(0x98b)); break;
    case '(': out_append(t, DS(0x9ab)); break;
    case ')': out_append(t, DS(0x992)); break;
    case '*': out_append(t, DS(0x917)); break;
    case '+': t->plus = 1; break;
    case ',': out_append(t, DS(0x9bf)); break;
    case '-': t->minus = 1; break;
    case '.':
        if (*next == '.') {
            while (*next == '.') next++;
            out_append(t, DS(0x9cc));
        } else if (IS_DIGIT(*next)) {
            if (!t->cents) { t->digit_mode = 1; out_append(t, DS(0x9cf)); }
        } else if (sentence_end(p)) out_append(t, DS(0x9d7));
        else out_append(t, DS(0x9da));
        break;
    case ':':
        if (p[1] == '=') { out_append(t, DS(0x996)); next++; }
        else out_append(t, DS(0x9a8));
        break;
    case ';': out_append(t, DS(0x9ee)); break;
    case '<':
        if (p[1] == '<') {
            p += 2;
            if (*p == '~') {
                p++;
                t->raw_mode = 1;
                next = p;
                next += raw_phonetics(t, p);
            } else next = (char *)ctl_push(t, p);
        } else if (p[1] == '=') { out_append(t, DS(0x8a8)); next++; }
        else if (p[1] == '>') { out_append(t, DS(0x8d5)); next++; }
        else out_append(t, DS(0x8f6));
        break;
    case '=': out_append(t, DS(0x9b1)); break;
    case '>':
        if (p[1] == '=') { out_append(t, DS(0x920)); next++; }
        else if (p[1] == '>') { ctl_pop(t); next++; }
        else out_append(t, DS(0x952));
        break;
    case '?': out_append(t, DS(0x9e8)); break;
    case '@': out_append(t, DS(0x96c)); break;
    case '^': out_append(t, DS(0x90b)); break;
    case '|': out_append(t, DS(0x9f1)); break;
    default: break;
    }
    return next;
}

/* ------------------------------------------------------------------ */
/* letter-to-sound rules (RULE/HASH tables of the built-in voice data)  */

/* [0ebc] one consonant (QU / GU count as one) */
static int m_consonant(PVText *t, const char **pp)
{
    const char *p = *pp;
    int c = SC(*p);
    if (lclass(c) & 1) { *pp = p + t->dir; return 0; }
    if (t->dir == -1) {
        if (c == 'U' && (p[-1] == 'G' || p[-1] == 'Q')) { *pp = p - 2; return 0; }
    } else {
        if ((c == 'Q' || c == 'G') && p[1] == 'U') { *pp = p + 2; return 0; }
    }
    return -1;
}

/* [0f9e] sibilant (CH / SH count as one) */
static int m_sibilant(PVText *t, const char **pp)
{
    const char *p = *pp;
    int c = SC(*p);
    if (lclass(c) & 2) { *pp = p + t->dir; return 0; }
    if (t->dir == 1) {
        if ((c == 'C' || c == 'S') && p[1] == 'H') { *pp = p + 2; return 0; }
    } else {
        if (c == 'H' && (p[-1] == 'C' || p[-1] == 'S')) { *pp = p - 2; return 0; }
    }
    return -1;
}

/* [1080] one vowel */
static int m_vowel(PVText *t, const char **pp)
{
    if (lclass(**pp) & 0x10) { *pp += t->dir; return 0; }
    return -1;
}

/* [10cc] one of a comma separated list of letter sequences */
static int m_list(PVText *t, const char **pp, const char *list)
{
    const char *s = *pp;
    while (*list) {
        if (*s == *list) {
            s += t->dir;
            list++;
            if (*list == ',') { *pp = s; return 0; }
        } else {
            while (*list != ',') list++;
            list++;
            s = *pp;
        }
    }
    return -1;
}

/* [1186] word ends in S or LY */
static int m_suffix_s_ly(const char **pp)
{
    const char *p = *pp;
    if (*p == 'S' && SC(p[1]) < 'A') return 0;
    if (*p == 'L' && p[1] == 'Y' && SC(p[2]) < 'A') return 0;
    return -1;
}

/* [1208] match a context pattern starting at p (direction t->dir).
 * Returns the rule pointer after the closing '{' or NULL. */
static const char *match_context(PVText *t, const char *p, const char *r, int nested)
{
    const char *res;
    if (*r == '{') return r + 1;
    for (;;) {
        int c = SC(*r);
        if (c == '{') return r + 1;
        if (lclass(c) == 0x80) {
            switch (c) {
            case '*':   /* one or more consonants */
                if (m_consonant(t, &p)) return 0;
                while (lclass(*p) & 1) {
                    if ((res = match_context(t, p, r + 1, 1)) != 0) return res;
                    p += t->dir;
                }
                break;
            case '$': if (m_vowel(t, &p)) return 0; break;
            case '^':
                if (*p == 'X' || m_consonant(t, &p)) return 0;
                break;
            case ':':   /* zero or more consonants */
                if (m_consonant(t, &p) && nested) return 0;
                while (lclass(*p) & 1) {
                    if ((res = match_context(t, p, r + 1, 1)) != 0) return res;
                    p += t->dir;
                }
                break;
            case '+':
                if (!(lclass(*p) & 0x20)) return 0;
                p += t->dir;
                break;
            case 'v':   /* zero or more vowels */
                if (m_vowel(t, &p) && nested) return 0;
                while (lclass(*p) & 0x10) {
                    if ((res = match_context(t, p, r + 1, 1)) != 0) return res;
                    p += t->dir;
                }
                break;
            case '%': if (m_list(t, &p, DS(0x8c))) return 0; break;
            case 'z': if (m_list(t, &p, DS(0x252))) return 0; break;
            case 'n': if (m_list(t, &p, DS(0x194))) return 0; break;
            case 'p': if (m_list(t, &p, DS(0x19a))) return 0; break;
            case 's': if (m_list(t, &p, DS(0x1a8))) return 0; break;
            case 't': if (m_list(t, &p, DS(0x1ca))) return 0; break;
            case 'w': if (m_list(t, &p, DS(0x236))) return 0; break;
            case 'y': if (m_list(t, &p, DS(0x23c))) return 0; break;
            case 'b': if (m_list(t, &p, DS(0x15c))) return 0; break;
            case '#':   /* one or more vowels */
                if (m_vowel(t, &p)) return 0;
                while (lclass(*p) & 0x10) {
                    if ((res = match_context(t, p, r + 1, 1)) != 0) return res;
                    p += t->dir;
                }
                break;
            case '.':
                if (!(lclass(*p) & 8)) return 0;
                p += t->dir;
                break;
            case '&': if (m_sibilant(t, &p)) return 0; break;
            case '@': if (m_list(t, &p, DS(0xe4))) return 0; break;
            case '!': if (m_suffix_s_ly(&p)) return 0; break;
            default: break;
            }
            r++;
        } else {
            if (SC(*p) != SC(*r++)) return 0;
            p += t->dir;
        }
    }
}

/* [0ce8] letter-to-sound conversion of an upper-case word */
static void letter_to_sound(PVEngine *e, const char *w, char *out)
{
    char *out_end = out + PV_LTS_MAX;
    PVText *t = &e->text;
    const char *rulebase = (const char *)e->voice.rule;
    const char *next_rule, *r, *q;

    while (*w == ' ') w++;
    for (;;) {
        if (*w == ' ') break;
        if (*w == '\'' || *w == '.') { w++; continue; }
        {
            int idx = SC(*w) - 'A';
            const unsigned char *h = e->voice.hash + idx * 2;
            next_rule = rulebase + (h[0] | (h[1] << 8));
        }
        for (;;) {
            q = w;
            r = next_rule;
            next_rule = r + SC(*r);
            r++;
            for (;;) {
                q++;
                if (*q != *r) break;
                r++;
            }
            if (*r != '{') continue;
            r++;
            t->dir = -1;
            r = match_context(t, w - 1, r, 0);
            if (!r) continue;
            t->dir = 1;
            r = match_context(t, q, r, 0);
            if (!r) continue;
            w = q;
            while (*r != '{' && out < out_end) *out++ = *r++;
            break;
        }
    }
    *out = 0;
}

/* ------------------------------------------------------------------ */
/* words                                                               */

/* [21ec] pronounceable upper-case word test: skip leading vowels, then
 * after one more letter there must be vowels followed by more text. */
static int has_vowel_cluster(const char *s)
{
    int n = 0;
    while (*s == ' ') s++;
    while (in_set(DS(0x814), SC(*s)) && *s) s++;
    if (slen(s) < 3) return 0;
    s++;
    while (in_set(DS(0x2dc), SC(*s)) && *s) { n++; s++; }
    if (n == 0 || slen(s) == 0) return 0;
    return 1;
}

/* [22f8] contains a vowel (after an initial Y) */
static int has_vowel(const char *s)
{
    while (*s == ' ') s++;
    if (*s == 'Y') s++;
    while (!in_set(DS(0x2dc), SC(*s)) && *s) s++;
    return *s != 0;
}

static void append_stress(PVText *t, char *buf, int stress)
{
    char two[2];
    scat(buf, DS(0xa85));
    two[0] = (char)('0' + stress);
    two[1] = 0;
    scat(buf, two);
    out_append(t, buf);
}

/* [34a4] words */
static char *say_word(PVEngine *e, char *p)
{
    PVText *t = &e->text;
    /* In the original the word buffer is preceded by the high byte of a
     * 16-bit local that is always 0 for normal words; letter-to-sound
     * contexts can look one byte before the buffer, so keep zero padding. */
    char wordbuf[8 + PV_WORD_MAX + 16], tmp[PV_LTS_MAX + 16];
    char *word = wordbuf + 8, *w, *q, *r;
    unsigned len = 0, wordlen, i;
    const PVDictEntry *de;

    if (t->dollar) { out_append(t, DS(0xa35)); t->dollar = 0; }
    if (t->minus) t->minus = 0;
    if (t->plus) { out_append(t, DS(0xa47)); t->plus = 0; }
    t->has_lower = 0;
    q = p;
    memset(wordbuf, 0, sizeof wordbuf);
    scopy(word, DS(0xa4e));
    w = word + 3;
    /* words longer than PV_WORD_LETTERS letters overran the original's
     * stack frame (it crashed); they are cut here instead */
    while ((IS_ALPHA(*q) || *q == '\'') && len < PV_WORD_LETTERS) {
        if (IS_LOWER(*q)) t->has_lower = 1;
        else if (IS_UPPER(*q) && len > 0 && IS_LOWER(q[1])) break;
        *w++ = *q;
        len++;
        q++;
    }
    *w = 0;
    wordlen = slen(word);
    w--;
    while (w > word && *w == '\'') { *w-- = 0; q--; }
    t->dollar = 0;
    w = word + 3;
    ascii_upper(w);

    if (t->prev_tok && IS_UPPER(*t->prev_tok)) {
        if (scmp(w, DS(0xa52)) == 0) { out_append(t, DS(0xa55)); return q; }
        if (scmp(w, DS(0xa60)) == 0) { out_append(t, DS(0xa63)); return q; }
        if (scmp(w, DS(0xa6e)) == 0) { out_append(t, DS(0xa71)); return q; }
    }
    r = q;
    while (*r == '.' || IS_SPACE(*r)) r++;
    if (IS_DIGIT(*r)) {
        for (i = 0; i < 13; i++) {
            if (scmp(w, DS(0x9f4 + i * 5)) == 0) {
                if (i == 12) out_append(t, DS(0x782));
                else out_append(t, DS(0x6ea + i * 0x13));
                return q;
            }
        }
    }
    if (*q == '.') {
        scat(w, DS(0xa7b));
        de = pv_dict_find(&e->dict, w);
        if (de) {
            out_append(t, de->phon);
            out_append(t, DS(0xa7d));
            q++;
            return q;
        }
        word[slen(word) - 1] = 0;
    }
    de = pv_dict_find(&e->dict, w);
    if (de) {
        char two[2];
        out_append(t, de->phon);
        scopy(tmp, DS(0xa80));
        two[0] = (char)(de->stress + '0');
        two[1] = 0;
        scat(tmp, two);
        out_append(t, tmp);
        return q;
    }
    if ((t->has_lower && has_vowel(word)) || has_vowel_cluster(word)) {
        unsigned n;
        int stress;
        scat(word, DS(0xa82));
        r = q;
        while (*r == ' ') r++;
        if (IS_ALPHA(*r)) {
            char two[2];
            two[0] = *r;
            two[1] = 0;
            scat(word, two);
        }
        ascii_upper(word);
        letter_to_sound(e, word, tmp);
        n = slen(tmp);
        if (S16(n) >= 2 && tmp[n - 1] == '*') { tmp[n - 1] = 0; stress = 2; }
        else stress = 1;
        append_stress(t, tmp, stress);
        if (slen(tmp) >= 142) t->stack_last = tmp[142];
        return q;
    }
    /* spell the word letter by letter */
    for (i = 0; i < wordlen; i++) {
        int c = SC(word[i]);
        if (c == ' ') continue;
        if (TOUP(c) == 'W') { out_append(t, DS(0xa87)); continue; }
        if (c == '.') continue;  /* unreachable in the original */
        if (c == '\'') {
            if (wordlen == i + 1 && (word[i + 1] == 's' || word[i + 1] == 'S')) {
                c = SC(word[i - 1]);
                scopy(tmp, DS(0x310 + (c - '0') * 10));
                if (tmp[slen(tmp) - 1] == 's' || tmp[slen(tmp) - 1] == 'H')
                    out_append(t, DS(0xa97));
                out_append(t, DS(0xa9b));
                i = wordlen;
            }
            continue;
        }
        if (IS_ALPHA(c)) out_append(t, DS(0x310 + (TOUP(c) - 'A') * 10));
    }
    return q;
}

/* ------------------------------------------------------------------ */
/* intonation                                                          */

typedef struct {
    const char *left_any;   /* alternatives that must precede        */
    const char *target;     /* phoneme(s) immediately before '@'     */
    int stress;             /* required stress digit or -1           */
    const char *right_any;  /* alternatives that must follow         */
    const char *repl;       /* replacement for target                */
} AlloRule;

/* [494e] */
static void get_allo(int i, AlloRule *r)
{
    static const unsigned short tab[10][5] = {
        {0xab3,0xab7,2,0xaba,0xaf7},{0xafa,0xafd,2,0xb00,0xb3d},
        {0xb40,0xb42,0xffff,0xb44,0xb46},{0xb49,0xb4b,0xffff,0xb4d,0xb4f},
        {0xb52,0xb54,0xffff,0xb56,0xb6e},{0xb71,0xb73,0xffff,0xb75,0xb8d},
        {0xb90,0xb92,0xffff,0xb94,0xbac},{0xbaf,0xbe1,0xffff,0xbe3,0xbf3},
        {0xbf6,0xc28,0xffff,0xc2a,0xc3a},{0xc3d,0xc72,0xffff,0xc74,0xc8c}
    };
    r->left_any = DS(tab[i][0]);
    r->target = DS(tab[i][1]);
    r->stress = tab[i][2] == 0xffff ? -1 : tab[i][2];
    r->right_any = DS(tab[i][3]);
    r->repl = DS(tab[i][4]);
}

/* [4c16] length of first comma separated alternative */
static unsigned alt_len(const char *s) { unsigned n = 0; while (*s && *s != ',') { s++; n++; } return n; }

/* [4c72] allophone rules applied at a stress mark '@' */
static void apply_allophones(char *start, char *at)
{
    int i;
    if (!at || !at[0] || !at[1]) return;
    for (i = 0; i < 10; i++) {
        AlloRule ru;
        char *p, *r;
        const char *alt;
        unsigned lt, l;
        get_allo(i, &ru);
        lt = slen(ru.target);
        if ((unsigned)(at - start) < lt) return;
        p = at - lt;
        if (sncmp(ru.target, p, lt) != 0) continue;
        alt = ru.left_any;
        while (*alt) {
            l = alt_len(alt);
            if ((unsigned)(p - start) >= l && sncmp(alt, p - l, l) == 0) break;
            alt += l;
            if (*alt == ',') alt++;
        }
        if (*alt == 0) continue;
        if (ru.stress != -1 && ru.stress != SC(at[1]) - '0') continue;
        r = at + 2;
        if (*r == '^') r++;
        alt = ru.right_any;
        while (*alt) {
            l = alt_len(alt);
            if (sncmp(alt, r, l) == 0) break;
            alt += l;
            if (*alt == ',') alt++;
        }
        if (*alt == 0) continue;
        {
            unsigned lr = slen(ru.repl), la = slen(at);
            if ((int)lt > (int)lr) {
                unsigned k = lt - lr;
                memmove(at - k, at, la);
                at -= k;
            } else if ((int)lt < (int)lr) {
                unsigned k = lr - lt;
                memmove(at + k, at, la);
                at += k;
            }
            memmove(at - lr, ru.repl, lr);
        }
        return;
    }
}

/* [3fe8] write a two digit pitch value */
static void put_pitch(PVText *t, int v, unsigned pos)
{
    if (v < 0) v = 0;
    if (v > 99) v = 99;
    t->out[pos] = (char)(v / 10 + '0');
    t->out[pos + 1] = (char)(v % 10 + '0');
}

/* [405c] assign pitch targets to every stressed syllable */
static void intonation(PVText *t)
{
    unsigned pos, i, end, n;
    int depth, base, delta, step, e;
    signed char arr[0x74];
    char last = t->stack_last, c;

    if (slen(t->out) < 2) return;  /* note: stack_last left untouched */
    pos = 0;
    base = (int)S16(10 * t->base_pitch);
    do {
        depth = 0;
        n = 0;
        i = pos;
        if (pos < slen(t->out) && slen(t->out) < 0xfa) {
            str_insert(DS(0xaa8), t->out, pos);
            t->out[pos] = (char)(base / 10 + '0');
            t->out[pos + 1] = (char)(base % 10 + '0');
        }
        for (;;) {
            i++;
            if (!(i < slen(t->out))) break;
            c = t->out[i];
            if (c == '(') depth++;
            if (c == ')') depth--;
            if (c == '@') {
                apply_allophones(t->out, t->out + i);
                if (depth == 0) {
                    if (n < 0x63) n++;
                    arr[n - 1] = (signed char)(SC(t->out[i + 1]) - '0');
                    arr[n] = 1;
                    i += 2;
                }
            }
            if (in_set(DS(0x2e4), SC(t->out[i]))) {
                if (depth != 0) {
                    t->out[i] = 'D';
                    t->out[i + 1] = '1';
                    i++;
                } else {
                    last = t->out[i];
                    t->out[i] = 'D';
                    t->out[i + 1] = '2';
                    i++;
                    break;
                }
            }
        }
        if (i > slen(t->out)) last = ' ';
        end = i;
        delta = 0;
        step = last == '!' ? 20 : 10;
        for (i = 0; i < n; i++) {
            unsigned q = U16((unsigned)U16((i + 1) * 40) / n);
            int s0, s1;
            e = (int)S16(base - q + delta);
            delta = 0;
            s0 = arr[i];
            s1 = arr[i + 1];
            if (s0 == 3 || s0 == 2 || s0 == 4) {
                if (s1 == 3 || s1 == 2 || s1 == 4) delta = -step;
                else delta = step;
            }
            arr[i] = (signed char)e;
        }
        if (n > 0) {
            switch (last) {
            case '.':
                arr[n - 1] = 0;
                if (n > 2) arr[n - 2] = 10;
                break;
            case ';':
                arr[n - 1] = 20;
                break;
            case '?':
                arr[n - 1] = 90;
                if (n > 1) arr[n - 2] = 70;
                break;
            default: break;
            }
        }
        i = 0;
        do {
            /* end is a 16-bit value in the original and can wrap below
             * zero; the scan then runs on past the string through the
             * rest of the segment, where the model's memory is zero
             * (no '(' or '@', so nothing changes). */
            c = pos < t->phys ? t->out[pos] : 0;
            if (c == '(') {
                depth = 1;
                str_delete(t->out, pos, 1);
                end--;
                do {
                    c = t->out[pos];
                    if (c == '(') { depth++; str_delete(t->out, pos, 1); end--; }
                    else if (c == ')') { depth--; str_delete(t->out, pos, 1); end--; }
                    else if (c == '@') { str_delete(t->out, pos, 2); end -= 2; }
                    else pos++;
                } while (depth != 0 && pos < slen(t->out));
            } else if (c == '@') {
                if (i < n) {
                    put_pitch(t, arr[i], pos);
                    pos++;
                } else {
                    str_delete(t->out, pos, 2);
                    pos--;
                    end -= 2;
                }
                i++;
            }
            pos++;
        } while (U16(pos) <= U16(end));
    } while (pos < slen(t->out));
    t->stack_last = last;
}

/* ------------------------------------------------------------------ */

void pv_text_init(PVText *t)
{
    int i;
    memset(t, 0, sizeof *t);
    for (i = 0; i < PV_CTL_DEPTH; i++) memcpy(t->ctl[i], pv_spch_data + 0x686 + i * 10, 10);
    t->base_pitch = (pv_spch_data[0x7de] | (pv_spch_data[0x7df] << 8));
}

/* Word map (extension): note where each token starts in the input and
 * which '^' of the transcription precedes it.  Only reads the output. */
static void record_word(PVText *t, unsigned long ofs)
{
    unsigned long len, i;
    if (!t->out) return;
    len = slen(t->out);
    if (len < t->scan_len) { t->scan_len = 0; t->scan_carets = 0; }
    for (i = t->scan_len; i < len; i++) if (t->out[i] == '^') t->scan_carets++;
    t->scan_len = len;
    if (t->nwords == t->words_cap) {
        unsigned nc = t->words_cap ? t->words_cap * 2 : 64;
        PVWordPos *n = (PVWordPos *)realloc(t->words, nc * sizeof *n);
        if (!n) return;
        t->words = n;
        t->words_cap = nc;
    }
    t->words[t->nwords].text_offset = ofs;
    t->words[t->nwords].caret = (long)t->scan_carets - 1;
    t->nwords++;
}

/* [58b2] TextToPhonetics + [1db4] */
char *pv_text_convert(PVEngine *e, const char *input)
{
    PVText *t = &e->text;
    char *text, *p, *cur, *res;
    const char *prev = 0;
    unsigned n = slen(input);

    text = (char *)calloc(n + 10 + 16, 1);
    if (!text) return 0;
    scopy(text, input);

    t->err = 0;
    t->overflow = 0;
    t->out = 0;
    t->cap = 0;
    t->phys = 0;
    if (!out_reserve(t, 0x800)) { t->err = PV_ERR_NOMEM; free(text); return 0; }
    t->raw_mode = 0;

    scat(text, DS(0x7e8));
    for (p = text; *p; p++)
        if (SC(*p) < 0x20 || SC(*p) > 0x7e) *p = ' ';
    p = text;
    out_append(t, DS(0x7ea));
    for (;;) {
        t->prev_tok = prev;
        cur = p;
        if (*cur == ' ') {
            while (*cur == ' ') cur++;
            if (*cur) out_append(t, DS(0x7ec));
        }
        prev = cur;
        if (*cur == 0) break;
        if (t->want_words) record_word(t, (unsigned long)(cur - text));
        if (in_set(DS(0x2ea), SC(*cur))) p = say_punct(t, cur);
        else if (IS_DIGIT(*cur) && looks_like_date(cur)) p = (char *)say_date(t, cur);
        else if (IS_DIGIT(*cur)) p = (char *)say_number(t, cur);
        else if (IS_ALPHA(*cur)) p = say_word(e, cur);
    }
    if (t->minus) { out_append(t, DS(0x7ee)); t->minus = 0; }
    if (t->plus) { out_append(t, DS(0x7f9)); t->plus = 0; }
    if (t->dollar) { out_append(t, DS(0x802)); t->dollar = 0; }
    free(text);
    if (t->overflow) {
        t->err = t->out ? PV_ERR_TOO_LONG : PV_ERR_NOMEM;
        free(t->out);
        t->out = 0;
        return 0;
    }
    intonation(t);
    /* intonation grows the string in place; past the block it crashed */
    if (slen(t->out) + 3 > t->cap) {
        t->err = PV_ERR_TOO_LONG;
        free(t->out);
        t->out = 0;
        return 0;
    }
    res = (char *)malloc(slen(t->out) + 1);
    if (res) scopy(res, t->out);
    else t->err = PV_ERR_NOMEM;
    free(t->out);
    t->out = 0;
    return res;
}
