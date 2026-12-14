/* pvsay: speak text to raw 8-bit PCM (test tool) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "provoice.h"
static int write_cb(void *u, const unsigned char *p, unsigned long n) { fwrite(p, 1, n, (FILE *)u); return 0; }
int main(int argc, char **argv)
{
    int err, i, speed = -1, pitch = -1, vol = -9, soft = 0;
    const char *dir = "." /* ignored: data is built in */, *out = "out.raw", *phon = 0;
    char *text = 0;
    FILE *f, *pf = 0;
    PVEngine *e;
    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-d")) dir = argv[++i];
        else if (!strcmp(argv[i], "-o")) out = argv[++i];
        else if (!strcmp(argv[i], "-p")) phon = argv[++i];
        else if (!strcmp(argv[i], "-speed")) speed = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-pitch")) pitch = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-vol")) vol = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-soft")) soft = 1;
        else if (!strcmp(argv[i], "-f")) { FILE *tf = fopen(argv[++i], "rb"); static char tb[65536]; size_t k = fread(tb, 1, sizeof tb - 1, tf); tb[k] = 0; fclose(tf); text = tb; }
        else text = argv[i];
    }
    if (!text) return 1;
    e = pv_create(&err);
    (void)dir;
    if (!e) { fprintf(stderr, "engine creation failed %d\n", err); return 2; }
    if (speed >= 0) pv_set_speed(e, speed);
    if (pitch >= 0) pv_set_pitch(e, pitch);
    if (vol != -9) pv_set_volume(e, vol);
    pv_set_software_volume(e, soft);
    f = fopen(out, "wb");
    if (phon) pf = fopen(phon, "wb");
    {
        char *buf = strcpy((char *)malloc(strlen(text) + 1), text), *s;
        for (s = pv_next_sentence(e, buf); s; s = pv_next_sentence(e, 0)) {
            char *ph = pv_text_to_phonetics(e, s);
            if (!ph) break;
            if (pf) fprintf(pf, "%s\n", ph);
            if (pv_speak_phonetics(e, ph, write_cb, f) == PV_ERR_ENGINE_FAULT) { pv_free(ph); fprintf(stderr, "engine fault\n"); break; }
            pv_free(ph);
        }
        free(buf);
    }
    fclose(f);
    if (pf) fclose(pf);
    pv_destroy(e);
    return 0;
}
