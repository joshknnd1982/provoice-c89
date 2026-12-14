/* Oracle driver: speaks text through the original FB_SPCH/FB_NGN/FB_11K8 binaries, captures PCM. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cpu.h"
#include "win16.h"

static int host, spch;
static u16 host_hwnd;
static u16 done_msg, done_wp; static int got_done;
static void host_wndproc(u16 hwnd, u16 msg, u16 wp, u32 lp) { (void)hwnd; (void)lp; if (verbose) fprintf(stderr, "host got msg %x wp %x lp %x\n", msg, wp, lp); }
static u32 api(const char *name, int n, const u16 *args) { u32 a = export_addr(spch, name); return call16((u16)(a >> 16), (u16)a, n, args); }
static u32 hostbuf_sel_alloc(const char *s, u32 *lin_out) {
    /* place string in host stack segment high area */
    static u16 off = 0x8000; u32 b = cpu.base[SS] + off; strcpy((char *)mem + b, s); u32 fp = ((u32)cpu.s[SS] << 16) | off; off += (u16)(strlen(s) + 1); if (lin_out) *lin_out = b; return fp;
}
static int drain(void) {
    /* run engine & timers until host receives the done message (or nothing left) */
    int guard = 0;
    for (;;) {
        int any = 0, i;
        Task *h = &tasks[host];
        while (h->nq) { Msg m = h->q[h->qh]; h->qh = (h->qh + 1) % QMAX; h->nq--;
            if (verbose) fprintf(stderr, "host msg %x wp %x lp %x\n", m.msg, m.wp, m.lp);
            if (m.msg == done_msg && m.wp == done_wp) got_done = 1; }
        if (got_done) return 1;
        for (i = 0; i < ntasks; i++) if (i != host && task_runnable(i)) { run_task_slice(i); any = 1; }
        if (!any) { if (!fire_next_timer()) return 0; }
        if (++guard > 10000000) return 0;
    }
}
static int nosynth;
int main(int argc, char **argv) {
    const char *out = "out.raw"; const char *text = 0; const char *phon_out = 0; int i; int speed = -1, pitch = -1, vol = -9;
    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-d")) strcpy(moddir, argv[++i]);
        else if (!strcmp(argv[i], "-o")) out = argv[++i];
        else if (!strcmp(argv[i], "-p")) phon_out = argv[++i];
        else if (!strcmp(argv[i], "-v")) verbose++;
        else if (!strcmp(argv[i], "-t")) trace = 1;
        else if (!strcmp(argv[i], "-n")) nosynth = 1;
        else if (!strcmp(argv[i], "-f")) { FILE *tf = fopen(argv[++i], "rb"); static char tb[65536]; size_t k = fread(tb, 1, sizeof tb - 1, tf); tb[k] = 0; fclose(tf); text = tb; }
        else if (!strcmp(argv[i], "-speed")) speed = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-pitch")) pitch = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-vol")) vol = atoi(argv[++i]);
        else text = argv[i];
    }
    if (!text) { fprintf(stderr, "usage: oracle [-d dir] [-o out.raw] [-p phon.txt] text\n"); return 1; }
    win16_init();
    host = new_native_task(); curtask = host;
    cpu = tasks[host].ctx; setseg(SS, cpu.s[SS]); setseg(DS, cpu.s[DS]); setseg(ES, 0); setseg(CS, cpu.s[SS]);
    native_wndproc = host_wndproc;
    spch = load_module("FB_SPCH.DLL"); if (spch < 0) return 1;
    { extern int watch405c; extern u16 spch_cs; spch_cs = mods[spch].seg_sel[0]; watch405c = getenv("WATCH405C") != 0; }
    { int k; for (k = 0; k < nmods; k++) init_dll(k); }
    host_hwnd = create_native_window(host);
    wavout = fopen(out, "wb");
    u16 a1[4] = { host_hwnd, 0, 0, 0 };
    u32 hs = api("OPENSPEECH", 4, a1);
    if (!hs) { fprintf(stderr, "OpenSpeech failed\n"); return 2; }
    u32 hsl = lin((u16)(hs >> 16), (u16)hs);
    if (verbose) fprintf(stderr, "speech struct at %08x err=%d\n", hs, (s16)rw(hsl + 0x2c));
    if (pitch >= 0) ww(hsl + 0, (u16)pitch);
    if (speed >= 0) ww(hsl + 2, (u16)speed);
    if (vol != -9) ww(hsl + 4, (u16)vol);
    done_msg = rw(hsl + 0xa); done_wp = rw(hsl + 0xc);
    FILE *pf = phon_out ? fopen(phon_out, "wb") : 0;
    u32 tfp;
    { /* text in its own global block so long texts fit */
      u16 sz[3] = { 0x42, 0, (u16)(strlen(text) + 16) }; (void)sz; }
    tfp = hostbuf_sel_alloc(text, 0);
    u32 sent; int first = 1;
    for (;;) {
        u16 a2[4] = { (u16)(hs >> 16), (u16)hs, first ? (u16)(tfp >> 16) : 0, first ? (u16)tfp : 0 };
        sent = api("NEXTSENTENCE", 4, a2); first = 0;
        if (!sent) break;
        u16 a3[5] = { (u16)(hs >> 16), (u16)hs, (u16)(sent >> 16), (u16)sent, 0 };
        u32 ph = api("TEXTTOPHONETICS", 5, a3);
        if (!ph) { fprintf(stderr, "TextToPhonetics returned NULL err=%d\n", (s16)rw(hsl + 0x2c)); break; }
        if (pf) { u32 p = lin((u16)(ph >> 16), (u16)ph); fprintf(pf, "%s\n", (char *)mem + p); fflush(pf); }
        if (nosynth) { u16 a5[2] = { (u16)(ph >> 16), (u16)ph }; api("MDDISPOSEPTR", 2, a5); continue; }
        got_done = 0;
        u16 a4[4] = { (u16)(hs >> 16), (u16)hs, (u16)(ph >> 16), (u16)ph };
        api("SPEAKPHONETICS", 4, a4);
        if (!drain()) { if (verbose) fprintf(stderr, "no done message\n"); }
        u16 a5[2] = { (u16)(ph >> 16), (u16)ph };
        api("MDDISPOSEPTR", 2, a5);
        if ((s16)rw(hsl + 0x2c) < 0) break;
    }
    /* flush remaining audio */
    drain();
    if (pf) fclose(pf);
    fclose(wavout);
    fprintf(stderr, "wrote %u bytes (%d Hz, %d bit), %llu instructions\n", wav_total, wav_rate, wav_bits, icount);
    return 0;
}
