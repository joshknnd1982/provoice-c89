/* SPDX-License-Identifier: MIT
 * sd_engine.c: a Speech Dispatcher output module for small speech engines.
 *
 * Speech Dispatcher starts the module and talks to it over stdin and stdout.
 * The sound goes to the server ("server" audio), which plays it, so the module
 * needs no sound library. One thread reads the server's commands, one speaks,
 * so a stop is taken at once. Each message ends with exactly one of the events
 * END, STOP and PAUSE.
 *
 *   sd_NAME [config file]             what Speech Dispatcher runs
 *   sd_NAME --wav FILE [-v VOICE] [-r RATE] [-p PITCH] TEXT
 *   sd_NAME --voices
 */
#define _GNU_SOURCE
#include <ctype.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "sd_engine.h"

#ifndef SDM_DATADIR
#define SDM_DATADIR ""
#endif

static pthread_mutex_t out_mx = PTHREAD_MUTEX_INITIALIZER;   /* stdout */
static pthread_mutex_t st_mx = PTHREAD_MUTEX_INITIALIZER;    /* what follows */
static pthread_cond_t st_cv = PTHREAD_COND_INITIALIZER;
static int busy, closing;
static volatile int stopping;            /* 1 stop, 2 pause */

enum { M_TEXT, M_CHAR, M_KEY, M_ICON };
static struct { char *data; int type; SdmParams p; int spell, caps; } job;

static struct {
    int rate, pitch, volume;             /* -100..100, as the server gives them */
    char synth_voice[128], lang[32], type[32];
    int spell, caps;
} set = { 0, 0, 100, "", "", "", 0, 0 };

/* the message being spoken */
static char **marks;                     /* names; a mark's id is its index */
static int nmarks, capmarks;
static FILE *wav;                        /* --wav: samples go here instead */

static void *need(void *p)
{
    if (!p) { fprintf(stderr, "sd_%s: out of memory\n", sdm_name); exit(1); }
    return p;
}

static void say(const char *s)
{
    pthread_mutex_lock(&out_mx);
    fputs(s, stdout);
    putchar('\n');
    fflush(stdout);
    pthread_mutex_unlock(&out_mx);
}

/* ------------------------------------------------------------------ sound */

static void send_audio(const short *pcm, int count)
{
    const unsigned char *b = (const unsigned char *)pcm;
    size_t i, n = (size_t)count * 2;
    const int one = 1;
    pthread_mutex_lock(&out_mx);
    printf("705-bits=16\n705-num_channels=1\n705-sample_rate=%d\n705-num_samples=%d\n"
           "705-big_endian=%d\n705-AUDIO%c", sdm_rate(), count, *(const char *)&one ? 0 : 1, 0);
    for (i = 0; i < n; i++) {
        if (b[i] == '\n' || b[i] == 0x7d) { putchar(0x7d); putchar(b[i] ^ 0x20); }
        else putchar(b[i]);
    }
    fputs("\n705 AUDIO\n", stdout);
    fflush(stdout);
    pthread_mutex_unlock(&out_mx);
}

#define BLOCK 2048
static short block[BLOCK];
static int nblock;

static void flush_block(void)
{
    if (nblock && !stopping) {
        if (wav) fwrite(block, 2, (size_t)nblock, wav);
        else send_audio(block, nblock);
    }
    nblock = 0;
}

int sdm_out(void *user, const short *pcm, int count, int mark)
{
    (void)user;
    if (stopping) return 1;
    if (count > 0) {
        while (count > 0) {
            int n = BLOCK - nblock < count ? BLOCK - nblock : count;
            memcpy(block + nblock, pcm, (size_t)n * 2);
            nblock += n; pcm += n; count -= n;
            if (nblock == BLOCK) flush_block();
        }
    } else if (mark >= 0 && mark < nmarks && marks[mark]) {
        flush_block();
        if (!wav && !stopping) {
            pthread_mutex_lock(&out_mx);
            printf("700-%s\n700 INDEX MARK\n", marks[mark]);
            fflush(stdout);
            pthread_mutex_unlock(&out_mx);
        }
        free(marks[mark]);               /* each is reported once */
        marks[mark] = NULL;
    }
    return stopping != 0;
}

int sdm_out_spread(const short *pcm, long count, int textlen,
                   const int *offs, const int *ids, int n)
{
    long done = 0;
    int i;
    for (i = 0; i < n; i++) {
        long at = textlen > 0 ? (long)((double)count * offs[i] / textlen) : 0;
        if (at > count) at = count;
        if (at > done && sdm_out(NULL, pcm + done, (int)(at - done), -1)) return 1;
        if (at > done) done = at;
        if (sdm_out(NULL, NULL, 0, ids[i])) return 1;
    }
    return count > done ? sdm_out(NULL, pcm + done, (int)(count - done), -1) : stopping != 0;
}

/* ------------------------------------------------------------------- text */

typedef struct { char *s; int len, cap; int *offs, *ids; int n, capn; } Text;

static void put(Text *t, const char *s, int n)
{
    if (t->len + n + 1 > t->cap) {
        t->cap = (t->len + n + 1) * 2 + 64;
        t->s = need(realloc(t->s, (size_t)t->cap));
    }
    memcpy(t->s + t->len, s, (size_t)n);
    t->len += n;
    t->s[t->len] = 0;
}

static void put_mark(Text *t, const char *name, int n)
{
    if (nmarks == capmarks) {
        capmarks = capmarks * 2 + 16;
        marks = need(realloc(marks, (size_t)capmarks * sizeof *marks));
    }
    marks[nmarks] = need(strndup(name, (size_t)n));
    if (t->n == t->capn) {
        t->capn = t->capn * 2 + 16;
        t->offs = need(realloc(t->offs, (size_t)t->capn * sizeof(int)));
        t->ids = need(realloc(t->ids, (size_t)t->capn * sizeof(int)));
    }
    t->offs[t->n] = t->len;
    t->ids[t->n++] = nmarks++;
}

/* U+00C0..U+00FF without their accents */
static const char *const plain[64] = {
    "A","A","A","A","A","A","AE","C","E","E","E","E","I","I","I","I",
    "D","N","O","O","O","O","O"," times ","O","U","U","U","U","Y","Th","ss",
    "a","a","a","a","a","a","ae","c","e","e","e","e","i","i","i","i",
    "d","n","o","o","o","o","o"," divided by ","o","u","u","u","u","y","th","y" };
/* U+0100..U+017F */
static const char latin_a[129] =
    "AaAaAaCcCcCcCcDdDdEeEeEeEeEeGgGgGgGgHhHhIiIiIiIiIiIiJjKkkLlLlLlLlLlNnNnNnnNnOoOoOoOo"
    "RrRrRrSsSsSsSsTtTtTtUuUuUuUuUuUuWwYyYZzZzZzs";

static void put_char(Text *t, unsigned c, const char *raw, int rawlen)
{
    char b;
    if (c < 0x20 || c == 0x7f || (c >= 0x80 && c < 0xa0) || c == 0xa0 || c == 0xfeff
        || (c >= 0x2000 && c <= 0x200f) || c == 0x2028 || c == 0x2029 || c == 0x202f) {
        if (c != 0xfeff && !(c >= 0x200b && c <= 0x200f)) put(t, " ", 1);
        return;
    }
    if (c < 0x80) { b = (char)c; put(t, &b, 1); return; }
    switch (c) {                         /* what every engine reads better plain */
    case 0x2018: case 0x2019: case 0x201b: case 0x2032: put(t, "'", 1); return;
    case 0x201c: case 0x201d: case 0x201e: case 0x2033: put(t, "\"", 1); return;
    case 0x2010: case 0x2011: case 0x2212: put(t, "-", 1); return;
    case 0x2012: case 0x2013: case 0x2014: case 0x2015: put(t, " - ", 3); return;
    case 0x2026: put(t, "...", 3); return;
    }
    if (sdm_charset == SDM_UTF8) { put(t, raw, rawlen); return; }
    if (c == 0x20ac) { put(t, " euros ", 7); return; }
    if (sdm_charset == SDM_CP1252 && c < 0x100) { b = (char)c; put(t, &b, 1); return; }
    switch (c) {
    case 0xa3: put(t, " pounds ", 8); return;
    case 0xa9: put(t, " copyright ", 11); return;
    case 0xae: put(t, " registered ", 12); return;
    case 0xb0: put(t, " degrees ", 9); return;
    case 0xb1: put(t, " plus or minus ", 15); return;
    case 0x152: put(t, "OE", 2); return;
    case 0x153: put(t, "oe", 2); return;
    }
    if (c >= 0xc0 && c < 0x100) { put(t, plain[c - 0xc0], (int)strlen(plain[c - 0xc0])); return; }
    if (c >= 0x100 && c - 0x100 < strlen(latin_a)) { put(t, &latin_a[c - 0x100], 1); return; }
    put(t, " ", 1);
}

/* One UTF-8 character; a bad byte counts as one Latin-1 character. */
static int utf8(const char *s, unsigned *c)
{
    const unsigned char *u = (const unsigned char *)s;
    int n = u[0] < 0x80 ? 1 : (u[0] & 0xe0) == 0xc0 ? 2 : (u[0] & 0xf0) == 0xe0 ? 3
          : (u[0] & 0xf8) == 0xf0 ? 4 : 0, i;
    if (n == 1) { *c = u[0]; return 1; }
    if (!n) { *c = u[0]; return 1; }
    *c = u[0] & (0xffu >> (n + 1));
    for (i = 1; i < n; i++) {
        if ((u[i] & 0xc0) != 0x80) { *c = u[0]; return 1; }
        *c = *c << 6 | (u[i] & 0x3f);
    }
    return n;
}

static void put_utf8(Text *t, const char *s, int len, int spell)
{
    int i = 0;
    while (i < len) {
        unsigned c;
        int n = utf8(s + i, &c);
        char one[2];
        if (n == 1 && (unsigned char)s[i] >= 0x80) {   /* not UTF-8 */
            one[0] = (char)(0xc0 | (c >> 6)); one[1] = (char)(0x80 | (c & 0x3f));
            put_char(t, c, one, 2);
        } else
            put_char(t, c, s + i, n);
        if (spell) put(t, " ", 1);
        i += n;
    }
}

static int entity(const char *s, unsigned *c)
{
    static const struct { const char *n; unsigned c; } e[] = {
        { "&lt;", '<' }, { "&gt;", '>' }, { "&amp;", '&' }, { "&quot;", '"' }, { "&apos;", '\'' } };
    size_t i;
    for (i = 0; i < sizeof e / sizeof *e; i++)
        if (!strncmp(s, e[i].n, strlen(e[i].n))) { *c = e[i].c; return (int)strlen(e[i].n); }
    if (s[1] == '#') {
        char *end;
        unsigned long v = s[2] == 'x' || s[2] == 'X' ? strtoul(s + 3, &end, 16) : strtoul(s + 2, &end, 10);
        if (*end == ';' && v > 0 && v < 0x110000) { *c = (unsigned)v; return (int)(end - s) + 1; }
    }
    return 0;
}

static void put_code(Text *t, unsigned c, int spell)
{
    char b[4];
    int n;
    if (c < 0x80) { b[0] = (char)c; n = 1; }
    else if (c < 0x800) { b[0] = (char)(0xc0 | c >> 6); b[1] = (char)(0x80 | (c & 63)); n = 2; }
    else if (c < 0x10000) { b[0] = (char)(0xe0 | c >> 12); b[1] = (char)(0x80 | (c >> 6 & 63));
                            b[2] = (char)(0x80 | (c & 63)); n = 3; }
    else { b[0] = (char)(0xf0 | c >> 18); b[1] = (char)(0x80 | (c >> 12 & 63));
           b[2] = (char)(0x80 | (c >> 6 & 63)); b[3] = (char)(0x80 | (c & 63)); n = 4; }
    put_utf8(t, b, n, spell);
}

static void put_ssml(Text *t, const char *s, int spell)
{
    while (*s) {
        if (*s == '<') {
            const char *end;
            if (!strncmp(s, "<!--", 4)) { end = strstr(s, "-->"); s = end ? end + 3 : s + strlen(s); continue; }
            end = strchr(s, '>');
            if (!end) return;
            if (!strncmp(s, "<mark", 5)) {
                const char *a = strstr(s, "name=");
                if (a && a < end && (a[5] == '"' || a[5] == '\'')) {
                    const char *q = strchr(a + 6, a[5]);
                    if (q && q < end) put_mark(t, a + 6, (int)(q - a - 6));
                }
            } else if (!strncmp(s, "<p", 2) || !strncmp(s, "</p", 3) || !strncmp(s, "<break", 6)
                       || !strncmp(s, "</s>", 4))
                put(t, " ", 1);
            s = end + 1;
        } else if (*s == '&') {
            unsigned c;
            int n = entity(s, &c);
            if (n) { put_code(t, c, spell); s += n; }
            else { put(t, "&", 1); s++; }
        } else {
            int n = (int)strcspn(s, "<&");
            put_utf8(t, s, n, spell);
            s += n;
        }
    }
}

/* names of single characters an engine would pass over in silence */
static const char *char_name(const char *s)
{
    static const char *const names[] = {
        " ", "space", "\t", "tab", "\n", "new line", "!", "exclamation mark", "\"", "quote",
        "#", "number sign", "$", "dollar", "%", "percent", "&", "and", "'", "apostrophe",
        "(", "left paren", ")", "right paren", "*", "star", "+", "plus", ",", "comma",
        "-", "dash", ".", "dot", "/", "slash", ":", "colon", ";", "semicolon", "<", "less than",
        "=", "equals", ">", "greater than", "?", "question mark", "@", "at", "[", "left bracket",
        "\\", "backslash", "]", "right bracket", "^", "caret", "_", "underscore", "`", "grave",
        "{", "left brace", "|", "vertical bar", "}", "right brace", "~", "tilde", NULL };
    int i;
    for (i = 0; names[i]; i += 2) if (!strcmp(names[i], s)) return names[i + 1];
    return NULL;
}

static void put_one(Text *t, const char *s, int caps)     /* one character */
{
    const char *n = char_name(s);
    if (n) { put(t, n, (int)strlen(n)); return; }
    if (s[0] && !s[1] && isalpha((unsigned char)s[0])) {
        char u = (char)toupper((unsigned char)s[0]);
        if (caps && isupper((unsigned char)s[0])) put(t, "capital ", 8);
        put(t, &u, 1);                   /* "a" alone would be the word */
        return;
    }
    put_utf8(t, s, (int)strlen(s), 0);
}

static void make_text(Text *t, char *data, int type, int spell, int caps)
{
    const char *s = data;
    unsigned c;
    char *u;
    if (type == M_CHAR) { put_one(t, !strcmp(data, "space") ? " " : data, caps); return; }
    if (type == M_KEY || type == M_ICON) {
        if (data[0] && !data[utf8(data, &c)]) { put_one(t, data, caps); return; }
        for (u = data; *u; u++) if (*u == '_' || (type == M_ICON && *u == '-')) *u = ' ';
        put_utf8(t, data, (int)strlen(data), 0);
        return;
    }
    while (isspace((unsigned char)*s)) s++;
    if (!strncmp(s, "<speak", 6) || !strncmp(s, "<?xml", 5)) {
        put_ssml(t, s, spell);
        for (u = t->s; u && isspace((unsigned char)*u); u++) ;
        if (u && *u && !u[utf8(u, &c)] && !isalnum((unsigned char)*u) && t->n == 0) {
            const char *n = char_name(u);          /* a lone sign, as a screen reader sends it */
            if (n) { t->len = 0; put(t, n, (int)strlen(n)); }
        }
    } else
        put_utf8(t, data, (int)strlen(data), spell);
}

/* The end of the piece of text that starts at a. */
static int piece(const char *s, int a, int len, int max)
{
    int i, comma = 0, blank = 0;
    if (!max) return len;
    for (i = a; i < len; i++) {
        if (strchr(".!?", s[i]) && (i + 1 == len || s[i + 1] == ' ' || s[i + 1] == '"' || s[i + 1] == ')')) {
            int j = i + 1;
            /* "Dr. Smith", "J. Smith": a full stop, but no end */
            int short_word = s[i] == '.' && ((i - a >= 1 && isupper((unsigned char)s[i - 1])
                             && (i - a == 1 || s[i - 2] == ' ' || s[i - 2] == '.'))
                             || (i - a >= 2 && (!strncasecmp(s + i - 2, "dr", 2) || !strncasecmp(s + i - 2, "mr", 2)
                                 || !strncasecmp(s + i - 2, "ms", 2) || !strncasecmp(s + i - 2, "st", 2))
                                 && (i - a == 2 || s[i - 3] == ' ')
                                 && isupper((unsigned char)s[i - 2])));
            while (j < len && (s[j] == '"' || s[j] == ')' || s[j] == ' ' || s[j] == '.' || s[j] == '!' || s[j] == '?')) j++;
            if (!short_word) return j;
        }
        if (s[i] == ',' || s[i] == ';' || s[i] == ':') comma = i + 1;
        if (s[i] == ' ') blank = i + 1;
        if (i - a + 1 >= max) return comma > a + max / 3 ? comma : blank > a ? blank : i + 1;
    }
    return len;
}

static void speak(char *data, int type, const SdmParams *p, int spell, int caps)
{
    Text t = { 0 };
    int a = 0, m = 0, i;
    nmarks = 0;
    nblock = 0;
    put(&t, "", 0);
    make_text(&t, data, type, spell, caps);
    while (a < t.len && !stopping) {
        int b = piece(t.s, a, t.len, sdm_max_chunk), first = m, sound = 0;
        char keep = t.s[b];
        while (m < t.n && (t.offs[m] < b || b == t.len)) t.offs[m++] -= a;
        for (i = a; i < b; i++) if (isalnum((unsigned char)t.s[i]) || (unsigned char)t.s[i] >= 0x80) sound = 1;
        t.s[b] = 0;
        if (sound) {
            if (a > 0 && sdm_gap_ms > 0) {
                static const short quiet[256];
                int g = (int)((long)sdm_gap_ms * sdm_rate() / 1000);
                for (; g > 0; g -= 256) sdm_out(NULL, quiet, g < 256 ? g : 256, -1);
            }
            sdm_speak(t.s + a, p, t.offs + first, t.ids + first, m - first);
        }
        /* marks the engine did not reach (nothing after them, or it failed) */
        for (i = first; i < m && !stopping; i++) sdm_out(NULL, NULL, 0, t.ids[i]);
        t.s[b] = keep;
        a = b;
    }
    for (i = 0; i < t.n && !stopping; i++) sdm_out(NULL, NULL, 0, t.ids[i]);
    flush_block();
    for (i = 0; i < nmarks; i++) { free(marks[i]); marks[i] = NULL; }
    free(t.s); free(t.offs); free(t.ids);
}

/* ------------------------------------------------------------------ voices */

static int same_language(const char *want, const char *have, int exact)
{
    size_t n = strcspn(want, "-_"), h = strcspn(have, "-_");
    if (exact) return !strcasecmp(want, have);
    return n == h && !strncasecmp(want, have, n);
}

static int pick_voice(void)
{
    int n, i, exact, want = 1, seen;
    const SdmVoice *v = sdm_voices(&n);
    char kind = 'm';
    if (set.synth_voice[0])
        for (i = 0; i < n; i++) if (!strcasecmp(v[i].name, set.synth_voice)) return i;
    if (!strncasecmp(set.type, "female", 6)) kind = 'f';
    if (!strncasecmp(set.type, "child", 5)) kind = 'c';
    if (set.type[0] && isdigit((unsigned char)set.type[strlen(set.type) - 1]))
        want = set.type[strlen(set.type) - 1] - '0';
    for (exact = 1; exact >= 0; exact--) {
        int first = -1, of_kind = -1;
        for (seen = 0, i = 0; i < n; i++) {
            if (set.lang[0] && !same_language(set.lang, v[i].lang, exact)) continue;
            if (first < 0) first = i;
            if (v[i].kind != kind) continue;
            if (of_kind < 0) of_kind = i;
            if (++seen == want) return i;
        }
        if (of_kind >= 0) return of_kind;
        if (first >= 0) return first;
    }
    return 0;
}

static void list_voices(char *args)
{
    int n, i, one = 0;
    const SdmVoice *v = sdm_voices(&n);
    char *save = NULL, *lang = strtok_r(args, " \n", &save), *variant = strtok_r(NULL, " \n", &save);
    pthread_mutex_lock(&out_mx);
    for (i = 0; i < n; i++) {
        if (lang && !same_language(lang, v[i].lang, strchr(lang, '-') != NULL)) continue;
        if (variant && strcasecmp(variant, v[i].variant)) continue;
        printf("200-%s\t%s\t%s\n", v[i].name, v[i].lang, v[i].variant);
        one = 1;
    }
    puts(one ? "200 OK VOICE LIST SENT" : "304 CANT LIST VOICES");
    fflush(stdout);
    pthread_mutex_unlock(&out_mx);
}

/* ---------------------------------------------------------------- protocol */

static char *line;
static size_t linecap;

static int read_line(void)
{
    ssize_t n = getline(&line, &linecap, stdin);
    if (n < 0) return 0;
    if (n && line[n - 1] == '\n') line[n - 1] = 0;
    return 1;
}

static void *speaker(void *unused)
{
    (void)unused;
    pthread_mutex_lock(&st_mx);
    for (;;) {
        while (!busy && !closing) pthread_cond_wait(&st_cv, &st_mx);
        if (closing) break;
        pthread_mutex_unlock(&st_mx);
        say("701 BEGIN");
        speak(job.data, job.type, &job.p, job.spell, job.caps);
        free(job.data);
        job.data = NULL;
        pthread_mutex_lock(&st_mx);
        say(stopping == 2 ? "704 PAUSE" : stopping ? "703 STOP" : "702 END");
        busy = 0;
        pthread_cond_broadcast(&st_cv);
    }
    pthread_mutex_unlock(&st_mx);
    return NULL;
}

static int percent(int v) { v = (v + 100) / 2; return v < 0 ? 0 : v > 100 ? 100 : v; }

static int cmd_speak(int type)
{
    char *text = need(calloc(1, 1));
    size_t len = 0;
    say("202 OK RECEIVING MESSAGE");
    for (;;) {
        const char *l;
        size_t n;
        if (!read_line()) { free(text); return 0; }
        if (!strcmp(line, ".")) break;
        l = line[0] == '.' ? line + 1 : line;
        n = strlen(l);
        text = need(realloc(text, len + n + 2));
        if (len) text[len++] = '\n';
        memcpy(text + len, l, n + 1);
        len += n;
    }
    if (!len) { free(text); say("301 ERROR CANT SPEAK"); return 1; }
    pthread_mutex_lock(&st_mx);
    while (busy) pthread_cond_wait(&st_cv, &st_mx);
    job.data = text;
    job.type = type;
    job.p.voice = pick_voice();
    job.p.rate = percent(set.rate);
    job.p.pitch = percent(set.pitch);
    job.p.volume = percent(set.volume);
    job.spell = set.spell;
    job.caps = set.caps;
    stopping = 0;
    say("200 OK SPEAKING");
    busy = 1;
    pthread_cond_broadcast(&st_cv);
    pthread_mutex_unlock(&st_mx);
    return 1;
}

static void cmd_stop(int how)
{
    pthread_mutex_lock(&st_mx);
    if (busy && !stopping) { stopping = how; sdm_abort(); }
    pthread_mutex_unlock(&st_mx);
}

static int set_var(const char *var, const char *val)
{
    int none = !strcmp(val, "NULL") || !strcmp(val, "none");
    if (!strcmp(var, "rate")) set.rate = atoi(val);
    else if (!strcmp(var, "pitch")) set.pitch = atoi(val);
    else if (!strcmp(var, "volume")) set.volume = atoi(val);
    else if (!strcmp(var, "voice")) snprintf(set.type, sizeof set.type, "%s", none ? "" : val);
    else if (!strcmp(var, "language")) snprintf(set.lang, sizeof set.lang, "%s", none ? "" : val);
    else if (!strcmp(var, "synthesis_voice")) snprintf(set.synth_voice, sizeof set.synth_voice, "%s", none ? "" : val);
    else if (!strcmp(var, "spelling_mode")) set.spell = !strcmp(val, "on");
    else if (!strcmp(var, "cap_let_recogn")) set.caps = !none;
    else if (strcmp(var, "pitch_range") && strcmp(var, "punctuation_mode")) return -1;
    return 0;
}

static int set_audio(const char *var, const char *val)
{
    return strcmp(var, "audio_output_method") || strcmp(val, "server") ? -1 : 0;
}

static int set_nothing(const char *var, const char *val) { (void)var; (void)val; return 0; }

static int cmd_params(const char *hello, const char *ok, int (*f)(const char *, const char *))
{
    const char *err = NULL;
    say(hello);
    for (;;) {
        char *eq;
        if (!read_line()) return 0;
        if (!strcmp(line, ".")) break;
        eq = strchr(line, '=');
        if (!eq) { err = "302 ERROR BAD SYNTAX"; continue; }
        *eq = 0;
        if (f(line, eq + 1)) err = "303 ERROR INVALID PARAMETER OR VALUE";
    }
    say(err ? err : ok);
    return 1;
}

static int serve(void)
{
    pthread_t th;
    char err[256] = "the engine did not start";
    if (!read_line() || strcmp(line, "INIT")) { fputs("The server did not start with INIT\n", stderr); return 1; }
    if (sdm_open(getenv("SDM_DATADIR") ? getenv("SDM_DATADIR") : SDM_DATADIR, err, sizeof err)) {
        printf("399-%s\n399 ERR CANT INIT MODULE\n", err);
        fflush(stdout);
        return 1;
    }
    printf("299-%s is ready.\n299 OK LOADED SUCCESSFULLY\n", sdm_name);
    fflush(stdout);
    if (pthread_create(&th, NULL, speaker, NULL)) return 1;
    while (read_line()) {
        int ok = 1;
        if (!strcmp(line, "SPEAK")) ok = cmd_speak(M_TEXT);
        else if (!strcmp(line, "CHAR")) ok = cmd_speak(M_CHAR);
        else if (!strcmp(line, "KEY")) ok = cmd_speak(M_KEY);
        else if (!strcmp(line, "SOUND_ICON")) ok = cmd_speak(M_ICON);
        else if (!strcmp(line, "STOP")) cmd_stop(1);
        else if (!strcmp(line, "PAUSE")) cmd_stop(2);
        else if (!strncmp(line, "LIST VOICES", 11)) list_voices(line + 11);
        else if (!strcmp(line, "SET")) ok = cmd_params("203 OK RECEIVING SETTINGS", "203 OK SETTINGS RECEIVED", set_var);
        else if (!strcmp(line, "AUDIO")) ok = cmd_params("207 OK RECEIVING AUDIO SETTINGS", "203 OK AUDIO INITIALIZED", set_audio);
        else if (!strcmp(line, "LOGLEVEL")) ok = cmd_params("207 OK RECEIVING LOGLEVEL SETTINGS", "203 OK LOGLEVEL SET", set_nothing);
        else if (!strncmp(line, "DEBUG", 5)) say(strstr(line, "OFF") ? "200 OK DEBUGGING OFF" : "200 OK DEBUGGING ON");
        else if (!strcmp(line, "QUIT")) {
            cmd_stop(1);
            pthread_mutex_lock(&st_mx);
            while (busy) pthread_cond_wait(&st_cv, &st_mx);
            closing = 1;
            pthread_cond_broadcast(&st_cv);
            pthread_mutex_unlock(&st_mx);
            pthread_join(th, NULL);
            say("210 OK QUIT");
            return 0;
        } else say("300 ERR UNKNOWN COMMAND");
        if (!ok) break;
    }
    return 0;                            /* the server is gone */
}

/* ------------------------------------------------------------ command line */

static void le(FILE *f, unsigned long v, int n) { while (n--) { fputc((int)(v & 255), f); v >>= 8; } }

static int to_wav(int argc, char **argv)
{
    char err[256] = "the engine did not start";
    SdmParams p = { 0, 50, 50, 100 };
    long bytes;
    int i = 3, k;
    size_t len;
    char *text;
    for (; i + 1 < argc && argv[i][0] == '-' && argv[i][1] && !argv[i][2]; i += 2) {
        if (argv[i][1] == 'v') {
            snprintf(set.synth_voice, sizeof set.synth_voice, "%s", argv[i + 1]);
            p.voice = pick_voice();
        } else if (argv[i][1] == 'r') p.rate = percent(atoi(argv[i + 1]));
        else if (argv[i][1] == 'p') p.pitch = percent(atoi(argv[i + 1]));
        else break;
    }
    if (i >= argc) { fprintf(stderr, "usage: sd_%s --wav FILE [-v VOICE] [-r RATE] [-p PITCH] TEXT\n", sdm_name); return 2; }
    if (sdm_open(getenv("SDM_DATADIR") ? getenv("SDM_DATADIR") : SDM_DATADIR, err, sizeof err)) {
        fprintf(stderr, "sd_%s: %s\n", sdm_name, err);
        return 1;
    }
    wav = fopen(argv[2], "wb");
    if (!wav) { perror(argv[2]); return 1; }
    fwrite("RIFF\0\0\0\0WAVEfmt ", 1, 16, wav);
    le(wav, 16, 4); le(wav, 1, 2); le(wav, 1, 2); le(wav, (unsigned long)sdm_rate(), 4);
    le(wav, (unsigned long)sdm_rate() * 2, 4); le(wav, 2, 2); le(wav, 16, 2);
    fwrite("data\0\0\0\0", 1, 8, wav);
    /* every word, so that the text needs no quotes */
    for (k = i, len = 1; k < argc; k++) len += strlen(argv[k]) + 1;
    text = need(malloc(len));
    *text = 0;
    for (k = i; k < argc; k++) {
        strcat(text, argv[k]);
        if (k + 1 < argc) strcat(text, " ");
    }
    speak(text, M_TEXT, &p, 0, 0);
    free(text);
    bytes = ftell(wav) - 44;
    fseek(wav, 4, SEEK_SET); le(wav, (unsigned long)bytes + 36, 4);
    fseek(wav, 40, SEEK_SET); le(wav, (unsigned long)bytes, 4);
    if (fclose(wav)) { perror(argv[2]); return 1; }
    return bytes > 0 ? 0 : 1;
}

int main(int argc, char **argv)
{
    if (argc > 2 && !strcmp(argv[1], "--wav")) return to_wav(argc, argv);
    if (argc > 1 && !strcmp(argv[1], "--voices")) {
        int n, i;
        const SdmVoice *v = sdm_voices(&n);
        for (i = 0; i < n; i++) printf("%s, %s\n", v[i].name, v[i].lang);
        return 0;
    }
    return serve();
}
