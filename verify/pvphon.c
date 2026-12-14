/* pvphon: print phonetics for text, sentence by sentence (test tool) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "provoice.h"
int main(int argc, char **argv)
{
    int err, i;
    const char *dir = "."; /* -d accepted for script compatibility; data is built in */
    char *text = 0, *s, *ph;
    PVEngine *e;
    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-d")) dir = argv[++i];
        else text = argv[i];
    }
    if (!text) return 1;
    e = pv_create(&err);
    (void)dir;
    if (!e) { fprintf(stderr, "engine creation failed %d\n", err); return 2; }
    text = strcpy((char *)malloc(strlen(text) + 1), text);
    for (s = pv_next_sentence(e, text); s; s = pv_next_sentence(e, 0)) {
        ph = pv_text_to_phonetics(e, s);
        if (!ph) break;
        printf("%s\n", ph);
        pv_free(ph);
    }
    pv_destroy(e);
    return 0;
}
