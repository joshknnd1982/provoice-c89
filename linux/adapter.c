/* SPDX-License-Identifier: MIT
 * adapter.c: ProVoice (Monologue for Windows) for the shared Speech Dispatcher module (sd_engine.c).
 * This licence covers the files in linux/ only, not the engine. */
#include "../nvda/dll/pvdll.c"
#include <stdio.h>
#include "sd_engine.h"

const char *const sdm_name = "provoice";
const int sdm_charset = SDM_ASCII;
const int sdm_max_chunk = 1000;
const int sdm_gap_ms = 150;
static void *h;

const SdmVoice *sdm_voices(int *n)
{
    static const SdmVoice v[] = { { "ProVoice", "en-US", "none", 'm' } };
    *n = 1;
    return v;
}
int sdm_rate(void) { return 11025; }
int sdm_open(const char *dir, char *err, int size)
{
    (void)dir;
    h = pvd_open();
    if (!h) snprintf(err, (size_t)size, "ProVoice did not start");
    return h ? 0 : -1;
}
int sdm_speak(const char *text, const SdmParams *p, const int *offs, const int *ids, int n)
{
    /* the same scales as in the NVDA add-on */
    int r = p->rate <= 50 ? -30 + p->rate * 80 / 50 : 50 + (p->rate - 50) * 60 / 50;
    int f = p->pitch <= 50 ? 10 + p->pitch * 40 / 50 : 50 + (p->pitch - 50) * 2;
    return pvd_speak(h, text, PVD_TRIM_LEADING | PVD_TRIM_TRAILING, r, f, 50, p->volume, 100,
                     sdm_out, NULL, offs, ids, n);
}
void sdm_abort(void) { if (h) pvd_abort(h); }
