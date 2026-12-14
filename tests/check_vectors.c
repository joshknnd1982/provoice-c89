/*
 * check_vectors - verify the library against reference vectors produced
 * by the original ProVoice binaries (see verify/gen_vectors.py).
 *
 * usage: check_vectors [vectors.txt]
 *
 * Uses only the library (the voice data and dictionary are built in).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "provoice.h"

static unsigned long crc_table[256];

static void crc_init(void)
{
    unsigned long c;
    int n, k;
    for (n = 0; n < 256; n++) {
        c = (unsigned long)n;
        for (k = 0; k < 8; k++) c = (c & 1) ? 0xEDB88320UL ^ (c >> 1) : c >> 1;
        crc_table[n] = c;
    }
}

static unsigned long crc_update(unsigned long crc, const unsigned char *p, unsigned long n)
{
    crc ^= 0xFFFFFFFFUL;
    while (n--) crc = crc_table[(crc ^ *p++) & 0xff] ^ (crc >> 8);
    return (crc ^ 0xFFFFFFFFUL) & 0xFFFFFFFFUL;
}

typedef struct { unsigned long crc, len; } Acc;

static int pcm_cb(void *u, const unsigned char *pcm, unsigned long n)
{
    Acc *a = (Acc *)u;
    a->crc = crc_update(a->crc, pcm, n);
    a->len += n;
    return 0;
}

static int hexval(int c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

int main(int argc, char **argv)
{
    const char *vec = "tests/vectors.txt";
    char *line;
    FILE *f;
    int total = 0, failed = 0;
    size_t cap = 1 << 20;

    if (argc > 1) vec = argv[1];
    crc_init();

    f = fopen(vec, "r");
    if (!f) { fprintf(stderr, "cannot open %s\n", vec); return 2; }
    line = (char *)malloc(cap);
    while (fgets(line, (int)cap, f)) {
        int pitch, speed, volume, soft, fault, got_fault = 0, err;
        unsigned long want_phon, want_pcm, want_len, phon_crc = 0;
        char *hex, *text, *s;
        size_t i, n;
        Acc acc;
        PVEngine *e;
        if (line[0] == '#' || line[0] == '\n') continue;
        if (sscanf(line, "%d %d %d %d\t%lx\t%lx\t%lu\t%d", &pitch, &speed, &volume, &soft,
                   &want_phon, &want_pcm, &want_len, &fault) != 8) continue;
        hex = strrchr(line, '\t') + 1;
        n = strcspn(hex, "\r\n") / 2;
        text = (char *)malloc(n + 1);
        for (i = 0; i < n; i++) text[i] = (char)(hexval(hex[2 * i]) * 16 + hexval(hex[2 * i + 1]));
        text[n] = 0;

        e = pv_create(&err);
        if (!e) { fprintf(stderr, "pv_create failed: %d\n", err); return 1; }
        if (pitch >= 0) pv_set_pitch(e, pitch);
        if (speed >= 0) pv_set_speed(e, speed);
        if (volume != -1) pv_set_volume(e, volume);
        pv_set_software_volume(e, soft);
        acc.crc = 0;
        acc.len = 0;
        /* the same loop as Monologue: sentence, phonetics, speech */
        for (s = pv_next_sentence(e, text); s; s = pv_next_sentence(e, 0)) {
            char *ph = pv_text_to_phonetics(e, s);
            int rc;
            if (!ph) break;
            phon_crc = crc_update(phon_crc, (const unsigned char *)ph, strlen(ph));
            phon_crc = crc_update(phon_crc, (const unsigned char *)"\n", 1);
            rc = pv_speak_phonetics(e, ph, pcm_cb, &acc);
            pv_free(ph);
            if (rc == PV_ERR_ENGINE_FAULT) { got_fault = 1; break; }
        }
        total++;
        if (phon_crc != want_phon || acc.crc != want_pcm || acc.len != want_len || got_fault != fault) {
            failed++;
            fprintf(stderr, "FAIL #%d: phon %08lx/%08lx pcm %08lx/%08lx len %lu/%lu fault %d/%d\n",
                    total, phon_crc, want_phon, acc.crc, want_pcm, acc.len, want_len, got_fault, fault);
        }
        pv_destroy(e);
        free(text);
    }
    fclose(f);
    free(line);
    printf("%d/%d vectors identical to the original engine\n", total - failed, total);
    return failed ? 1 : 0;
}
