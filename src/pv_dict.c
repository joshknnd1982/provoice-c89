/*
 * pv_dict.c - exception dictionary (FB_DEFLT.DIC), port of DictNew [0124]
 * and DictFind [0370] / binary search [0450].
 *
 * The original FB_DEFLT.DIC is built in (pv_dict_data.c) and loaded by
 * pv_create(); other dictionaries in the same format can be loaded.
 *
 * File format (little endian):
 *   u16 count, u16 pool_size,
 *   count * { u16 stress; u32 word_offset; u32 phonetics_offset; },
 *   pool_size bytes of NUL terminated strings.
 * Entries are sorted by word (upper case).
 */
#include <stdlib.h>
#include <string.h>
#include "pv_internal.h"

static unsigned rd16(const unsigned char *p) { return (unsigned)p[0] | ((unsigned)p[1] << 8); }

void pv_dict_free(PVDict *d)
{
    free(d->entries);
    free(d->pool);
    d->entries = 0;
    d->pool = 0;
    d->count = 0;
    d->pool_size = 0;
}

int pv_dict_load(PVDict *d, const unsigned char *data, unsigned long len)
{
    unsigned count, pool, i;
    unsigned long need;
    pv_dict_free(d);
    d->active = 1;
    if (!data || len < 4) return PV_ERR_DICT;
    count = rd16(data);
    pool = rd16(data + 2);
    need = (unsigned long)U16(count * 10) + pool + 4;
    if (U16(count * 10) == 0 || pool == 0 || need != len) return PV_ERR_DICT;
    d->entries = (PVDictEntry *)calloc(count, sizeof *d->entries);
    d->pool = (char *)calloc(pool + 1, 1);
    if (!d->entries || !d->pool) { pv_dict_free(d); return PV_ERR_NOMEM; }
    memcpy(d->pool, data + 4 + (unsigned long)count * 10, pool);
    for (i = 0; i < count; i++) {
        const unsigned char *e = data + 4 + (unsigned long)i * 10;
        unsigned wo = rd16(e + 2), po = rd16(e + 6);
        d->entries[i].stress = (int)S16(rd16(e));
        d->entries[i].word = d->pool + (wo < pool ? wo : pool);
        d->entries[i].phon = d->pool + (po < pool ? po : pool);
    }
    d->count = count;
    d->pool_size = pool;
    return PV_OK;
}

static int scmp(const char *a, const char *b)
{
    while (*a && *a == *b) { a++; b++; }
    if ((unsigned char)*a == (unsigned char)*b) return 0;
    return (unsigned char)*a < (unsigned char)*b ? -1 : 1;
}

/* [0450] binary search, mode 0 (exact match) */
static int dict_search(const PVDict *d, const char *word)
{
    int lo = 0, hi, mid, c;
    if (!d->entries) return -1;
    hi = (int)d->count - 1;
    do {
        mid = (hi + lo) / 2;
        c = scmp(d->entries[mid].word, word);
        if (c == 0) return mid;
        if (c > 0) hi = mid - 1;
        if (c < 0) lo = mid + 1;
    } while (lo < hi);
    mid = (hi + lo) / 2;
    if (mid < 0 || mid >= (int)d->count) return -1;
    c = scmp(d->entries[mid].word, word);
    if (c == 0) return mid;
    return -1;
}

const PVDictEntry *pv_dict_find(const PVDict *d, const char *word)
{
    char buf[512];
    size_t n = strlen(word), i;
    int idx;
    if (!d->active) return 0;
    if (n >= sizeof buf) return 0;
    for (i = 0; i <= n; i++) {
        char c = word[i];
        if (c >= 'a' && c <= 'z') c -= 32;
        buf[i] = c;
    }
    idx = dict_search(d, buf);
    return idx < 0 ? 0 : &d->entries[idx];
}
