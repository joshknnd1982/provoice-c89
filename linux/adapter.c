/* SPDX-License-Identifier: MIT
 * adapter.c: ProVoice (Monologue for Windows) for the shared Speech Dispatcher module (sd_engine.c).
 * This licence covers the files in linux/ only, not the engine. */
#include "../nvda/dll/pvdll.c"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "sd_engine.h"

const char *const sdm_name = "provoice";
const int sdm_charset = SDM_ASCII;
const int sdm_max_chunk = 1000;
const int sdm_gap_ms = 150;
const int sdm_cut_at_marks = 0;
const char *const sdm_names = "()\"*^";
const int sdm_has_pitch = 1;
const int sdm_has_range = 1;
static void *h;

const SdmVoice *sdm_voices(int *n)
{
    static const SdmVoice v[] = { { "ProVoice", "en-US", "none", 'm' } };
    *n = 1;
    return v;
}
static char dict_file[SDM_FILE];
enum { O_PAUSES, O_RAW, O_DICTFILE };
SdmOption sdm_options[] = {
    SDM_NUMBER("Pauses", "how long the pauses at commas and between sentences are, in percent", 0, 100, 100),
    SDM_YES_NO("EmbeddedCommands", "whether the engine's own commands in a text, such as <<P7>>, are obeyed", 0),
    SDM_NAMED_FILE("Dictionary", "an exception dictionary of your own, in the format of FB_DEFLT.DIC", dict_file),
    SDM_END };
#define OPT(o) (sdm_options[o].value)
int sdm_rate(void) { return 11025; }
int sdm_open(const char *dir, char *err, int size)
{
    (void)dir;
    h = pvd_open();
    if (!h) snprintf(err, (size_t)size, "ProVoice did not start");
    return h ? 0 : -1;
}
void sdm_configure(void)
{
    PVEngine *e = ((PVD *)h)->e;
    if (*dict_file && pv_load_dictionary_file(e, dict_file) == PV_OK) return;
    if (*dict_file) fprintf(stderr, "sd_provoice: %s is not a ProVoice dictionary\n", dict_file);
    pv_load_default_dictionary(e);
}
int sdm_speak(const char *text, const SdmParams *p, const int *offs, const int *ids, int n)
{
    /* the same scales as in the NVDA add-on */
    int r = p->rate <= 50 ? -30 + p->rate * 80 / 50 : 50 + (p->rate - 50) * 60 / 50;
    int f = p->pitch <= 50 ? 10 + p->pitch * 40 / 50 : 50 + (p->pitch - 50) * 2;
    char *s = strdup(text), *c;
    int rc;
    if (!s) return -1;
    if (!OPT(O_RAW))                     /* "<<" starts the engine's commands, and this is someone's text */
        for (c = s; (c = strstr(c, "<<")); ) c[1] = ' ';
    rc = pvd_speak(h, s, 0, r, f, p->range, p->volume, OPT(O_PAUSES),
                   sdm_out, NULL, offs, ids, n);
    free(s);
    return rc;
}
void sdm_abort(void) { if (h) pvd_abort(h); }
