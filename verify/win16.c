/* Win16 environment shim: NE loader, KERNEL/USER/MMSYSTEM subset, cooperative tasks. Test oracle only. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <stdarg.h>
#include "cpu.h"
#include "win16.h"

static u32 linear_top = 0x100000;
static u32 lalloc(u32 n) { u32 a = (linear_top + 15) & ~15u; linear_top = a + n; if (linear_top > MEMSIZE - 0x100000) { fprintf(stderr, "out of linear memory\n"); exit(9); } memset(mem + a, 0, n); return a; }

/* ---------- modules ---------- */
Module mods[16]; int nmods;
char moddir[512] = ".";
FILE *wavout; /* captured PCM */
u32 wav_total;
int wav_bits = 8, wav_rate = 11025, wav_ch = 1;
int verbose = 0;

/* ---------- thunks ---------- */
typedef void (*ApiFn)(void);
typedef struct { const char *mod; int ord; const char *name; ApiFn fn; int argbytes; } Api;
#define MAXTHUNK 1024
static Api thunks[MAXTHUNK]; static int nthunks;
#define RET_THUNK 0xFFF0
static u16 sp_arg_base;
static u16 A16(int off) { return rw(cpu.base[SS] + (u16)(cpu.r[SP] + 4 + off)); }
static u32 A32(int off) { return A16(off) | ((u32)A16(off + 2) << 16); }
static u32 FP(int off) { u32 p = A32(off); return p ? lin((u16)(p >> 16), (u16)p) : 0; } /* far ptr to linear */
static void retf_n(int n) { u16 ip = pop16(); u16 cs = pop16(); cpu.r[SP] += n; cpu.ip = ip; setseg(CS, cs); }
static int cur_api_bytes; static int api_blocked;
static void RET(u16 ax) { cpu.r[AX] = ax; }
static void RET32(u32 v) { cpu.r[AX] = (u16)v; cpu.r[DX] = (u16)(v >> 16); }
static char *cstr(u32 a, char *buf, int max) { int i; for (i = 0; i < max - 1 && mem[a + i]; i++) buf[i] = mem[a + i]; buf[i] = 0; return buf; }

/* ---------- tasks & windows ---------- */
Task tasks[8]; int ntasks; int curtask = -1;
typedef struct { u16 hwnd; u32 wndproc; int task; int native; char cls[64]; } Wnd;
static Wnd wnds[32]; static int nwnds;
typedef struct { char name[64]; u32 wndproc; u16 hinst; } WClass;
static WClass classes[16]; static int nclasses;
static char regmsgs[64][64]; static int nregmsgs;
u32 vtime = 1000; /* virtual ms */
typedef struct { int active; u32 due; u32 cb; u32 user; int period; u16 id; u16 ds; } Timer;
static Timer timers[32];
void (*native_wndproc)(u16 hwnd, u16 msg, u16 wp, u32 lp);

static Wnd *findwnd(u16 h) { int i; for (i = 0; i < nwnds; i++) if (wnds[i].hwnd == h) return &wnds[i]; return 0; }
void post_msg(int task, u16 hwnd, u16 msg, u16 wp, u32 lp) {
    Task *t = &tasks[task];
    if (t->nq >= QMAX) { fprintf(stderr, "queue overflow\n"); exit(10); }
    Msg *m = &t->q[(t->qh + t->nq) % QMAX]; m->hwnd = hwnd; m->msg = msg; m->wp = wp; m->lp = lp; m->time = vtime; t->nq++;
}

/* call into 16-bit code (far pascal or cdecl), nested */
u32 call16(u16 cs, u16 ip, int nargs, const u16 *args) {
    CPU save = cpu; int i;
    for (i = 0; i < nargs; i++) push16(args[i]);
    push16(THUNK_SEL); push16(RET_THUNK);
    setseg(CS, cs); cpu.ip = ip;
    for (;;) {
        cpu_run(0xffff, 0xffff, 0, 0);
        if (cpu.s[CS] == THUNK_SEL && cpu.ip == RET_THUNK) break;
        if (api_blocked) { fprintf(stderr, "blocking call inside nested call16 (task %d)\n", curtask); exit(11); }
    }
    u32 r = cpu.r[AX] | ((u32)cpu.r[DX] << 16);
    /* restore everything except memory */
    cpu = save; setseg(CS, cpu.s[CS]); setseg(DS, cpu.s[DS]); setseg(ES, cpu.s[ES]); setseg(SS, cpu.s[SS]);
    return r;
}
/* call wndproc in the context (stack, DS) of its owning task */
static u32 call_wndproc(Wnd *w, u16 hwnd, u16 msg, u16 wp, u32 lp) {
    if (w->native) { if (native_wndproc) native_wndproc(hwnd, msg, wp, lp); return 0; }
    Task *t = &tasks[w->task];
    CPU save = cpu; int savetask = curtask;
    if (w->task != curtask) {
        /* switch to target task's stack */
        cpu = t->ctx; setseg(SS, cpu.s[SS]); setseg(DS, cpu.s[DS]); setseg(ES, cpu.s[ES]); setseg(CS, cpu.s[CS]);
        cpu.r[SP] -= 64; curtask = w->task;
    }
    setseg(DS, t->ds);
    u16 a[5] = { hwnd, msg, wp, (u16)(lp >> 16), (u16)lp };
    u32 r = call16((u16)(w->wndproc >> 16), (u16)w->wndproc, 5, a);
    if (savetask != curtask) { curtask = savetask; }
    cpu = save; setseg(CS, cpu.s[CS]); setseg(DS, cpu.s[DS]); setseg(ES, cpu.s[ES]); setseg(SS, cpu.s[SS]);
    return r;
}
u32 send_msg(u16 hwnd, u16 msg, u16 wp, u32 lp) { Wnd *w = findwnd(hwnd); if (!w) return 0; return call_wndproc(w, hwnd, msg, wp, lp); }

/* run a task until it blocks */
int task_runnable(int i) { Task *t = &tasks[i]; if (!t->alive || t->native) return 0; if (t->waiting_msg) return t->nq > 0; return 1; }
void run_task_slice(int i) {
    if (!task_runnable(i)) return;
    CPU save = cpu; int savetask = curtask;
    if (savetask >= 0) tasks[savetask].ctx = save;
    cpu = tasks[i].ctx; setseg(CS, cpu.s[CS]); setseg(DS, cpu.s[DS]); setseg(ES, cpu.s[ES]); setseg(SS, cpu.s[SS]);
    curtask = i; tasks[i].waiting_msg = 0;
    api_blocked = 0;
    for (;;) {
        cpu_run(0xffff, 0xffff, 0, 0);
        if (api_blocked) break;
        if (cpu.s[CS] == THUNK_SEL && cpu.ip == RET_THUNK) { fprintf(stderr, "task returned to RET thunk?\n"); exit(12); }
        if (!tasks[i].alive) break;
    }
    api_blocked = 0;
    tasks[i].ctx = cpu;
    curtask = savetask; cpu = save; setseg(CS, cpu.s[CS]); setseg(DS, cpu.s[DS]); setseg(ES, cpu.s[ES]); setseg(SS, cpu.s[SS]);
}
static int in_yield;
void yield_others(void) {
    int i;
    if (in_yield > 4) return;
    in_yield++;
    for (i = 0; i < ntasks; i++) if (i != curtask) run_task_slice(i);
    in_yield--;
}
/* advance virtual time to next timer and fire it; returns 0 if none */
int fire_next_timer(void) {
    int i, best = -1;
    for (i = 0; i < 32; i++) if (timers[i].active && (best < 0 || timers[i].due < timers[best].due)) best = i;
    if (best < 0) return 0;
    Timer *tm = &timers[best];
    if (tm->due > vtime) vtime = tm->due;
    if (!tm->period) tm->active = 0; else tm->due += tm->period;
    /* callback: void CALLBACK TimeProc(UINT id, UINT msg, DWORD user, DWORD dw1, DWORD dw2) */
    u16 a[8] = { tm->id, 0, (u16)(tm->user >> 16), (u16)tm->user, 0, 0, 0, 0 };
    CPU save = cpu;
    /* run on host task stack */
    call16((u16)(tm->cb >> 16), (u16)tm->cb, 8, a);
    cpu = save;
    return 1;
}

/* ---------- local heap (per segment) ---------- */
typedef struct { u16 sel; u16 start, end; u16 off[1024]; u16 size[1024]; int n; } LHeap;
static LHeap lheaps[8]; static int nlheaps;
static LHeap *getlheap(u16 sel) { int i; for (i = 0; i < nlheaps; i++) if (lheaps[i].sel == sel) return &lheaps[i]; return 0; }
static u16 local_alloc(LHeap *h, u16 flags, u16 size) {
    /* first fit over sorted blocks */
    u32 need = (size + 3) & ~1u; if (need < 4) need = 4; u32 pos = h->start; int i, j;
    for (i = 0; i <= h->n; i++) {
        u32 nextstart = (i < h->n) ? h->off[i] - 2 : h->end;
        if (pos + 2 + need <= nextstart) {
            for (j = h->n; j > i; j--) { h->off[j] = h->off[j - 1]; h->size[j] = h->size[j - 1]; }
            h->off[i] = (u16)(pos + 2); h->size[i] = size; h->n++;
            ww(selbase(h->sel) + pos, size);
            if (flags & 0x40) memset(mem + selbase(h->sel) + pos + 2, 0, size);
            return (u16)(pos + 2);
        }
        if (i < h->n) pos = h->off[i] + ((h->size[i] + 3) & ~1u);
        if (i < h->n && pos < h->off[i] + 4) pos = h->off[i] + 4;
    }
    return 0;
}
static int local_find(LHeap *h, u16 off) { int i; for (i = 0; i < h->n; i++) if (h->off[i] == off) return i; return -1; }
static void local_free(LHeap *h, u16 off) { int i = local_find(h, off), j; if (i < 0) return; for (j = i; j < h->n - 1; j++) { h->off[j] = h->off[j + 1]; h->size[j] = h->size[j + 1]; } h->n--; }

/* ---------- global heap ---------- */
typedef struct { u16 sel; u32 base; u32 size; int nsel; u16 flags; int lock; } GBlk;
static GBlk gblks[4096]; static int ngblks;
static GBlk *findg(u16 h) { int i; h |= 7; for (i = 0; i < ngblks; i++) if (gblks[i].sel == (h | 7) && gblks[i].size != 0xffffffff) return &gblks[i]; return 0; }
typedef struct { u32 base; u16 sel; int nsel; } FreeG;
static FreeG freeg[4096]; static int nfreeg;
static void global_release(GBlk *g) { if (nfreeg < 4096) { freeg[nfreeg].base = g->base; freeg[nfreeg].sel = g->sel; freeg[nfreeg].nsel = g->nsel; nfreeg++; } g->size = 0xffffffff; g->sel = 0; }
static u16 global_alloc(u16 flags, u32 size) {
    u32 sz = size ? size : 1; int nsel = (int)((sz + 0xffff) >> 16), k, fi;
    u32 base = 0; u16 sel = 0;
    for (fi = nfreeg - 1; fi >= 0; fi--) if (freeg[fi].nsel == nsel) { base = freeg[fi].base; sel = freeg[fi].sel; freeg[fi] = freeg[--nfreeg]; break; }
    if (!sel) { base = lalloc(nsel * 0x10000u); sel = alloc_sel_range(nsel); }
    memset(mem + base, 0, nsel * 0x10000u);
    for (k = 0; k < nsel; k++) { ldt[(sel >> 3) + k].base = base + k * 0x10000u; ldt[(sel >> 3) + k].limit = (k == nsel - 1) ? ((sz - 1) & 0xffff) : 0xffff; ldt[(sel >> 3) + k].used = 1; }
    GBlk *g = 0; { int gi; for (gi = 0; gi < ngblks; gi++) if (gblks[gi].sel == 0) { g = &gblks[gi]; break; } }
    if (!g) g = &gblks[ngblks++];
    g->sel = sel; g->base = base; g->size = size; g->nsel = nsel; g->flags = flags; g->lock = 0;
    return sel;
}

/* ---------- NE loader ---------- */
static int rd16(const u8 *p) { return p[0] | (p[1] << 8); }
static void patch_imports(Module *m);
static u32 resolve_export(Module *m, const char *name, int ord);
static void dll_prolog_patch(Module *m);

static int find_module(const char *name) { int i; for (i = 0; i < nmods; i++) if (!strcasecmp(mods[i].name, name)) return i; return -1; }
static char *nametab_lookup(Module *m, int ord, char *out) {
    int pass; for (pass = 0; pass < 2; pass++) {
        const u8 *d = m->file; u32 p = pass == 0 ? m->ne + rd16(d + m->ne + 0x26) : (u32)(d[m->ne + 0x2c] | (d[m->ne + 0x2d] << 8) | (d[m->ne + 0x2e] << 16) | (d[m->ne + 0x2f] << 24));
        if (!p) continue;
        int first = 1;
        while (d[p]) { int l = d[p]; int o = rd16(d + p + 1 + l); if (!first && o == ord) { memcpy(out, d + p + 1, l); out[l] = 0; return out; } first = 0; p += 3 + l; }
    }
    return 0;
}
static int name_to_ord(Module *m, const char *name) {
    int pass; for (pass = 0; pass < 2; pass++) {
        const u8 *d = m->file; u32 p = pass == 0 ? m->ne + rd16(d + m->ne + 0x26) : (u32)(d[m->ne + 0x2c] | (d[m->ne + 0x2d] << 8) | (d[m->ne + 0x2e] << 16) | (d[m->ne + 0x2f] << 24));
        if (!p) continue;
        while (d[p]) { int l = d[p]; int o = rd16(d + p + 1 + l); if ((int)strlen(name) == l && !strncasecmp((char *)d + p + 1, name, l)) return o; p += 3 + l; }
    }
    return -1;
}
static void parse_entries(Module *m) {
    const u8 *d = m->file; u32 p = m->ne + rd16(d + m->ne + 4); int ord = 1;
    for (;;) {
        int cnt = d[p], seg = d[p + 1]; p += 2; if (!cnt) break;
        int i; for (i = 0; i < cnt; i++) {
            if (seg == 0) { ord++; continue; }
            if (seg == 0xff) { m->ent_seg[ord] = d[p + 3]; m->ent_off[ord] = rd16(d + p + 4); m->ent_flags[ord] = d[p]; p += 6; }
            else { m->ent_seg[ord] = seg; m->ent_off[ord] = rd16(d + p + 1); m->ent_flags[ord] = d[p]; p += 3; }
            ord++;
        }
    }
    m->nent = ord;
}

int load_module(const char *fname) {
    char path[1024], base[64]; int i;
    const char *b = strrchr(fname, '\\'); if (!b) b = strrchr(fname, '/'); b = b ? b + 1 : fname;
    for (i = 0; b[i] && b[i] != '.' && i < 60; i++) base[i] = toupper((unsigned char)b[i]); base[i] = 0;
    int e = find_module(base); if (e >= 0) { mods[e].usage++; return e; }
    snprintf(path, sizeof path, "%s/%s", moddir, b);
    FILE *f = fopen(path, "rb");
    if (!f) { /* try upper case */
        char ub[256]; for (i = 0; b[i]; i++) ub[i] = toupper((unsigned char)b[i]); ub[i] = 0;
        snprintf(path, sizeof path, "%s/%s", moddir, ub); f = fopen(path, "rb"); }
    if (!f) { fprintf(stderr, "cannot open module %s\n", fname); return -1; }
    fseek(f, 0, SEEK_END); long len = ftell(f); fseek(f, 0, SEEK_SET);
    Module *m = &mods[nmods]; memset(m, 0, sizeof *m);
    m->file = malloc(len); m->flen = len; if (fread(m->file, 1, len, f) != (size_t)len) exit(1); fclose(f);
    strcpy(m->name, base); m->usage = 1;
    const u8 *d = m->file; m->ne = d[0x3c] | (d[0x3d] << 8);
    u32 ne = m->ne;
    m->flags = rd16(d + ne + 0x0c); m->autodata = rd16(d + ne + 0x0e); m->heap = rd16(d + ne + 0x10); m->stack = rd16(d + ne + 0x12);
    m->ip = rd16(d + ne + 0x14); m->cs = rd16(d + ne + 0x16); m->sp = rd16(d + ne + 0x18); m->ss = rd16(d + ne + 0x1a);
    m->nseg = rd16(d + ne + 0x1c); int nmod = rd16(d + ne + 0x1e);
    int segtab = rd16(d + ne + 0x22), modref = rd16(d + ne + 0x28), impn = rd16(d + ne + 0x2a);
    int align = rd16(d + ne + 0x32);
    m->nimpmods = nmod;
    for (i = 0; i < nmod; i++) { int o = rd16(d + ne + modref + i * 2); u32 p = ne + impn + o; memcpy(m->impmods[i], d + p + 1, d[p]); m->impmods[i][d[p]] = 0; }
    m->impnames = ne + impn;
    int modidx = nmods++;
    /* load imported modules first (DLLs) */
    for (i = 0; i < nmod; i++) {
        if (!strcmp(m->impmods[i], "KERNEL") || !strcmp(m->impmods[i], "USER") || !strcmp(m->impmods[i], "GDI") || !strcmp(m->impmods[i], "MMSYSTEM")) continue;
        char fn[80]; snprintf(fn, sizeof fn, "%s.DLL", m->impmods[i]);
        if (load_module(fn) < 0) { fprintf(stderr, "missing dependency %s\n", fn); exit(1); }
    }
    m = &mods[modidx];
    for (i = 0; i < m->nseg; i++) {
        int off = rd16(d + ne + segtab + i * 8) << align, ln = rd16(d + ne + segtab + i * 8 + 2), fl = rd16(d + ne + segtab + i * 8 + 4), mn = rd16(d + ne + segtab + i * 8 + 6);
        if (!ln && off) ln = 0x10000; if (!mn) mn = 0x10000;
        int isdata = fl & 1;
        u32 alloc = (isdata && i + 1 == m->autodata) ? 0x10000 : (u32)(mn > ln ? mn : ln);
        if (alloc < 16) alloc = 16;
        u32 base = lalloc(alloc < 0x10000 ? 0x10000 : alloc);
        if (off) memcpy(mem + base, d + off, ln);
        m->seg_sel[i] = alloc_sel(base, alloc - 1, !isdata);
        m->seg_base[i] = base; m->seg_len[i] = ln; m->seg_flags[i] = fl; m->seg_off[i] = off; m->seg_min[i] = mn;
    }
    parse_entries(m);
    m->ds = m->autodata ? m->seg_sel[m->autodata - 1] : 0;
    m->hinst = m->ds ? m->ds : m->seg_sel[0];
    m->hmod = alloc_sel(0, 0, 0);
    patch_imports(m);
    if (m->flags & 0x8000) dll_prolog_patch(m);
    return modidx;
}

static u16 thunk_for(const char *mod, int ord, const char *name);
static void patch_imports(Module *m) {
    const u8 *d = m->file; int i;
    for (i = 0; i < m->nseg; i++) {
        if (!(m->seg_flags[i] & 0x100) || !m->seg_off[i]) continue;
        u32 p = m->seg_off[i] + m->seg_len[i]; int n = rd16(d + p), j; p += 2;
        u8 *sd = mem + m->seg_base[i];
        for (j = 0; j < n; j++, p += 8) {
            int at = d[p], rt = d[p + 1], off = rd16(d + p + 2), a = rd16(d + p + 4), bb = rd16(d + p + 6);
            u16 tsel = 0, toff = 0; int kind = rt & 3;
            if (kind == 0) {
                if (a == 0xff) { tsel = m->seg_sel[m->ent_seg[bb] - 1]; toff = m->ent_off[bb]; }
                else { tsel = m->seg_sel[a - 1]; toff = bb; }
            } else if (kind == 1 || kind == 2) {
                const char *mn = m->impmods[a - 1]; char nm[128] = ""; int ord = -1;
                if (kind == 1) ord = bb; else { u32 q = m->impnames + bb; memcpy(nm, d + q + 1, d[q]); nm[d[q]] = 0; }
                int mi = find_module(mn);
                if (mi >= 0) {
                    Module *tm = &mods[mi]; if (ord < 0) ord = name_to_ord(tm, nm);
                    if (ord < 0) { fprintf(stderr, "unresolved %s.%s\n", mn, nm); exit(1); }
                    tsel = tm->seg_sel[tm->ent_seg[ord] - 1]; toff = tm->ent_off[ord];
                } else {
                    /* constants */
                    if (!strcmp(mn, "KERNEL") && ord == 113) { tsel = 0; toff = 3; }
                    else if (!strcmp(mn, "KERNEL") && ord == 114) { tsel = 0; toff = 8; }
                    else if (!strcmp(mn, "KERNEL") && ord == 178) { tsel = 0; toff = 0x0425; }
                    else { tsel = THUNK_SEL; toff = thunk_for(mn, ord, nm); }
                }
            } else continue; /* osfixup: ignore */
            int pos = off, guard = 0;
            for (;;) {
                int next = sd[pos] | (sd[pos + 1] << 8);
                switch (at) {
                case 0: sd[pos] = (u8)toff; break; /* low byte */
                case 2: if (rt & 4) { u16 v = (u16)(rd16(sd + pos) + tsel); sd[pos] = (u8)v; sd[pos+1] = (u8)(v>>8); } else { sd[pos] = (u8)tsel; sd[pos + 1] = (u8)(tsel >> 8); } break;
                case 3: if (rt & 4) { u16 v = (u16)(rd16(sd + pos) + toff); sd[pos] = (u8)v; sd[pos+1] = (u8)(v>>8); } else { sd[pos] = (u8)toff; sd[pos + 1] = (u8)(toff >> 8); } sd[pos + 2] = (u8)tsel; sd[pos + 3] = (u8)(tsel >> 8); break;
                case 5: if (rt & 4) { u16 v = (u16)(rd16(sd + pos) + toff); sd[pos] = (u8)v; sd[pos+1] = (u8)(v>>8); } else { sd[pos] = (u8)toff; sd[pos + 1] = (u8)(toff >> 8); } break;
                default: fprintf(stderr, "reloc type %d\n", at); exit(1);
                }
                if (rt & 4) break;
                if (next == 0xffff || ++guard > 10000) break;
                pos = next;
            }
        }
    }
}
static void dll_prolog_patch(Module *m) {
    int o;
    for (o = 1; o < m->nent; o++) {
        if (!m->ent_seg[o]) continue;
        u8 *p = mem + m->seg_base[m->ent_seg[o] - 1] + m->ent_off[o];
        if (p[0] == 0x8c && p[1] == 0xd8 && p[2] == 0x90) { p[0] = 0xb8; p[1] = (u8)m->ds; p[2] = (u8)(m->ds >> 8); }
        else if (p[0] == 0x1e && p[1] == 0x58) { p[0] = 0xb8; p[1] = (u8)m->ds; p[2] = (u8)(m->ds >> 8); }
    }
}
u32 export_addr(int mi, const char *name) {
    Module *m = &mods[mi]; int ord = name_to_ord(m, name); if (ord < 0) { fprintf(stderr, "no export %s\n", name); exit(1); }
    return ((u32)m->seg_sel[m->ent_seg[ord] - 1] << 16) | m->ent_off[ord];
}

/* start module: DLL init or task creation */
static u16 psp_sel;
void init_dll(int mi) {
    Module *m = &mods[mi];
    if (m->inited) return; m->inited = 1;
    CPU save = cpu;
    cpu.r[DI] = m->hinst; cpu.r[CX] = m->heap; cpu.r[SI] = 0; setseg(ES, 0); setseg(DS, m->ds);
    u16 dummy[1];
    call16(m->seg_sel[m->cs - 1], m->ip, 0, dummy);
    u16 ax = cpu.r[AX]; (void)ax;
    cpu = save; setseg(CS, cpu.s[CS]); setseg(DS, cpu.s[DS]); setseg(ES, cpu.s[ES]); setseg(SS, cpu.s[SS]);
}
int create_task(int mi) {
    Module *m = &mods[mi]; int ti = ntasks++; Task *t = &tasks[ti]; memset(t, 0, sizeof *t);
    t->alive = 1; t->mod = mi; t->ds = m->ds;
    CPU c; memset(&c, 0, sizeof c);
    c.s[CS] = m->seg_sel[m->cs - 1]; c.ip = m->ip;
    c.s[DS] = m->ds; c.s[SS] = m->ds; c.s[ES] = psp_sel;
    u16 sp = m->sp ? m->sp : 0xfffe;
    if (!m->sp) { u32 top = m->seg_min[m->autodata - 1] + m->heap + m->stack; if (top > 0xfffe) top = 0xfffe; sp = (u16)(top & ~1u); }
    c.r[SP] = sp; c.r[BX] = m->stack; c.r[CX] = m->heap; c.r[DI] = m->hinst; c.r[SI] = 0; c.flags = 0x202;
    t->ctx = c; t->sp0 = sp;
    /* stack info in DGROUP */
    u32 db = selbase(m->ds);
    ww(db + 0x0a, (u16)(sp - m->stack)); ww(db + 0x0c, (u16)(sp - m->stack)); ww(db + 0x0e, sp);
    return ti;
}
int new_native_task(void) {
    int ti = ntasks++; Task *t = &tasks[ti]; memset(t, 0, sizeof *t); t->alive = 1; t->native = 1; t->mod = -1;
    u32 base = lalloc(0x10000); u16 sel = alloc_sel(base, 0xffff, 0);
    t->ds = sel; t->ctx.s[SS] = sel; t->ctx.s[DS] = sel; t->ctx.r[SP] = 0xfff0;
    return ti;
}

/* ---------- API implementations ---------- */
#define API(name) static void name(void)
static FILE *files[32];
static u16 hinst_to_mod(u16 h) { int i; for (i = 0; i < nmods; i++) if (mods[i].hinst == h || mods[i].hmod == h) return (u16)i; return 0xffff; }

API(k_FatalExit) { fprintf(stderr, "FatalExit(%d)\n", A16(0)); exit(20); }
API(k_GetVersion) { RET32(0x0500 << 16 | 0x0a03); }
API(k_LocalInit) { u16 seg = A16(4), start = A16(2), end = A16(0);
    if (!seg) seg = cpu.s[DS];
    LHeap *h = getlheap(seg); if (!h) h = &lheaps[nlheaps++];
    memset(h, 0, sizeof *h); h->sel = seg;
    int mi; u16 dlen = 0; for (mi = 0; mi < nmods; mi++) if (mods[mi].ds == seg) dlen = (u16)mods[mi].seg_min[mods[mi].autodata - 1];
    if (start == 0) { h->start = (u16)((dlen + 15) & ~15); h->end = (u16)(h->start + end); if (h->end < h->start + 0x4000) h->end = 0xf000; }
    else { h->start = start; h->end = end; }
    if (h->end > 0xf000 || h->end < h->start) h->end = 0xf000;
    ww(selbase(seg) + 6, h->start);
    RET(1); }
static LHeap *curlheap(void) { LHeap *h = getlheap(cpu.s[DS]); if (!h) { h = &lheaps[nlheaps++]; memset(h, 0, sizeof *h); h->sel = cpu.s[DS]; h->start = 0x8000; h->end = 0xf000; } return h; }
API(k_LocalAlloc) { u16 fl = A16(2), sz = A16(0); RET(local_alloc(curlheap(), fl, sz)); }
API(k_LocalReAlloc) { u16 hm = A16(4), sz = A16(2), fl = A16(0); LHeap *h = curlheap(); int i = local_find(h, hm); if (i < 0) { RET(0); return; }
    if (fl & 0x80) { RET(hm); return; }
    u16 old = h->size[i]; if (sz <= ((old + 1) & ~1)) { h->size[i] = sz; RET(hm); return; }
    if (i + 1 >= h->n || h->off[i] + ((sz + 3) & ~1u) + 2 <= h->off[i + 1]) { if (h->off[i] + ((sz+3)&~1u) <= h->end) { h->size[i] = sz; if (fl & 0x40) memset(mem + selbase(h->sel) + hm + old, 0, sz - old); RET(hm); return; } }
    u8 tmp[65536]; memcpy(tmp, mem + selbase(h->sel) + hm, old); local_free(h, hm);
    u16 n = local_alloc(h, fl & 0x40, sz); if (!n) { RET(0); return; }
    memcpy(mem + selbase(h->sel) + n, tmp, old); RET(n); }
API(k_LocalFree) { local_free(curlheap(), A16(0)); RET(0); }
API(k_LocalSize) { LHeap *h = curlheap(); int i = local_find(h, A16(0)); RET(i < 0 ? 0 : h->size[i]); }
API(k_GlobalAlloc) { u16 fl = A16(4); u32 sz = A32(0); RET(global_alloc(fl, sz)); }
API(k_GlobalReAlloc) { u16 hm = A16(6); u32 sz = A32(2); u16 fl = A16(0); GBlk *g = findg(hm); if (!g) { RET(0); return; }
    if (fl & 0x80) { RET(hm); return; }
    if (sz <= (u32)g->nsel * 0x10000u) { if (sz > g->size) memset(mem + g->base + g->size, 0, sz - g->size); g->size = sz; RET(g->sel); return; }
    u32 osz = g->size; u32 obase = g->base;
    u16 n = global_alloc(g->flags, sz); GBlk *ng = findg(n); memcpy(mem + ng->base, mem + obase, osz);
    g = findg(hm); global_release(g); RET(n); }
API(k_GlobalFree) { GBlk *g = findg(A16(0)); if (g) global_release(g); RET(0); }
API(k_GlobalLock) { GBlk *g = findg(A16(0)); if (!g) { RET32(0); return; } g->lock++; RET32((u32)g->sel << 16); }
API(k_GlobalUnlock) { GBlk *g = findg(A16(0)); if (g && g->lock) g->lock--; RET(0); }
API(k_GlobalSize) { GBlk *g = findg(A16(0)); RET32(g ? g->size : 0); }
API(k_GlobalHandle) { u16 s = A16(0); RET32(((u32)s << 16) | s); }
API(k_LockSegment) { RET(A16(0) == 0xffff ? cpu.s[DS] : A16(0)); }
API(k_UnlockSegment) { RET(A16(0)); }
API(k_GetModuleUsage) { u16 m = hinst_to_mod(A16(0)); RET(m == 0xffff ? 0 : mods[m].usage); }
API(k_GetModuleFileName) { u16 h = A16(6); u32 buf = FP(2); u16 n = A16(0); u16 m = hinst_to_mod(h); char s[128];
    snprintf(s, sizeof s, "C:\\WINDOWS\\%s.%s", m == 0xffff ? "X" : mods[m].name, (m != 0xffff && (mods[m].flags & 0x8000)) ? "DLL" : "EXE");
    strncpy((char *)mem + buf, s, n); RET((u16)strlen(s)); }
API(k_GetInstanceData) { RET(0); }
/* resources */
typedef struct { int mi; u32 off, len; u16 hres, hmem; } Res;
static Res res[512]; static int nres;
static int match_rname(Module *m, u32 tabbase, u16 id, u32 farp, int istype) {
    char want[128]; (void)istype;
    if ((farp >> 16) == 0) { return id == (0x8000 | (u16)farp); }
    cstr(lin((u16)(farp >> 16), (u16)farp), want, 128);
    if (want[0] == '#') return id == (0x8000 | (u16)atoi(want + 1));
    if (id & 0x8000) return 0;
    const u8 *d = m->file; u32 p = tabbase + id; int l = d[p];
    return (int)strlen(want) == l && !strncasecmp((char *)d + p + 1, want, l);
}
API(k_FindResource) { u16 h = A16(8); u32 name = A32(4), type = A32(0); u16 mi = hinst_to_mod(h);
    if (mi == 0xffff) { RET(0); return; }
    Module *m = &mods[mi]; const u8 *d = m->file; u32 tab = m->ne + rd16(d + m->ne + 0x24); u32 p = tab; int sh = rd16(d + p); p += 2;
    while (rd16(d + p)) { u16 tid = rd16(d + p); int cnt = rd16(d + p + 2), k; p += 8;
        for (k = 0; k < cnt; k++, p += 12) {
            u16 rid = rd16(d + p + 6);
            if (match_rname(m, tab, tid, type, 1) && match_rname(m, tab, rid, name, 0)) {
                int i; for (i = 0; i < nres; i++) if (res[i].mi == mi && res[i].off == (u32)rd16(d + p) << sh) { RET(res[i].hres); return; }
                Res *r = &res[nres]; r->mi = mi; r->off = (u32)rd16(d + p) << sh; r->len = (u32)rd16(d + p + 2) << sh; r->hres = (u16)(0x4000 + nres); r->hmem = 0; nres++;
                RET(r->hres); return; }
        } }
    RET(0); }
API(k_LoadResource) { u16 hr = A16(0); if (hr < 0x4000 || hr >= 0x4000 + nres) { RET(0); return; }
    Res *r = &res[hr - 0x4000];
    if (!r->hmem) { r->hmem = global_alloc(0, r->len); memcpy(mem + selbase(r->hmem), mods[r->mi].file + r->off, r->len); }
    RET(r->hmem); }
API(k_LockResource) { u16 h = A16(0); RET32(h ? (u32)h << 16 : 0); }
API(k_FreeResource) { RET(0); }
/* files */
API(k_OpenFile) { char nm[260], path[1024]; cstr(FP(6), nm, 260); u32 of = FP(2); u16 style = A16(0);
    char *b = strrchr(nm, '\\'); b = b ? b + 1 : nm; snprintf(path, sizeof path, "%s/%s", moddir, b);
    if (style & 0x4000) { RET(0xffff); return; }
    const char *md = (style & 3) == 0 ? "rb" : ((style & 0x1000) ? "w+b" : "r+b");
    FILE *f = fopen(path, md);
    if (!f) { char up[260]; int i; for (i = 0; b[i]; i++) up[i] = toupper((unsigned char)b[i]); up[i] = 0; snprintf(path, sizeof path, "%s/%s", moddir, up); f = fopen(path, md); }
    if (!f) { if (verbose) fprintf(stderr, "OpenFile %s fail\n", nm); RET(0xffff); return; }
    int i; for (i = 5; i < 32; i++) if (!files[i]) break; files[i] = f;
    if (of) { mem[of] = 136; strncpy((char *)mem + of + 8, nm, 128); }
    if (style & 0x0200) { /* OF_EXIST */ fclose(f); files[i] = 0; }
    RET((u16)i); }
API(k__lclose) { u16 h = A16(0); if (h < 32 && files[h]) { fclose(files[h]); files[h] = 0; } RET(0); }
API(k__lread) { u16 h = A16(6); u32 buf = FP(2); u16 n = A16(0); if (h >= 32 || !files[h]) { RET(0xffff); return; } RET((u16)fread(mem + buf, 1, n, files[h])); }
API(k__lwrite) { u16 h = A16(6); u32 buf = FP(2); u16 n = A16(0); if (h >= 32 || !files[h]) { RET(0xffff); return; } RET((u16)fwrite(mem + buf, 1, n, files[h])); }
API(k__llseek) { u16 h = A16(6); s32 off = (s32)A32(2); u16 org = A16(0); if (h >= 32 || !files[h]) { RET32(0xffffffff); return; } fseek(files[h], off, org); RET32((u32)ftell(files[h])); }
API(k_lstrcpy) { u32 d = FP(4), s = FP(0); u32 i = 0; do { mem[d + i] = mem[s + i]; } while (mem[s + i++]); RET32(A32(4)); }
API(k_lstrlen) { u32 s = FP(0); u16 n = 0; while (mem[s + n]) n++; RET(n); }
API(k_InitTask) {
    Task *t = &tasks[curtask]; Module *m = &mods[t->mod];
    cpu.r[AX] = 1; cpu.r[BX] = 0x81; setseg(ES, psp_sel); cpu.r[CX] = m->stack; cpu.r[DX] = 1; cpu.r[DI] = m->hinst; cpu.r[SI] = 0;
    /* InitTask also does LocalInit for the task's DGROUP */
    LHeap *h = getlheap(m->ds); if (!h) { h = &lheaps[nlheaps++]; memset(h, 0, sizeof *h); h->sel = m->ds; h->start = (u16)((m->seg_min[m->autodata - 1] + 15) & ~15); h->end = (u16)(t->sp0 - m->stack); }
}
API(k_LoadLibrary) { char nm[260]; cstr(FP(0), nm, 260); int mi = load_module(nm); if (mi < 0) { RET(2); return; } init_dll(mi); RET(mods[mi].hinst); }
API(k_FreeLibrary) { u16 m = hinst_to_mod(A16(0)); if (m != 0xffff && mods[m].usage) mods[m].usage--; RET(0); }
API(k_GetDOSEnvironment) { static u16 envsel; if (!envsel) { u32 b = lalloc(16); envsel = alloc_sel(b, 15, 0); } RET32((u32)envsel << 16); }
API(k_FatalAppExit) { char s[256]; cstr(FP(0), s, 256); fprintf(stderr, "FatalAppExit: %s\n", s); exit(21); }
API(k_WinExec) { char nm[260]; cstr(FP(2), nm, 260); int mi = load_module(nm); if (mi < 0) { RET(2); return; }
    if (verbose) fprintf(stderr, "WinExec %s\n", nm);
    create_task(mi); RET(mods[mi].hinst); }
API(k_WaitEvent) { RET(0); }
void dos_int21(void) {
    u8 ah = cpu.r[AX] >> 8;
    switch (ah) {
    case 0x30: cpu.r[AX] = 0x0005; cpu.r[BX] = 0; cpu.r[CX] = 0; break;
    case 0x44: if ((cpu.r[AX] & 0xff) == 0) { cpu.r[DX] = cpu.r[BX] < 3 ? 0x80d3 : 0x0002; cpu.flags &= ~F_CF; } else { cpu.flags &= ~F_CF; } break;
    case 0x19: cpu.r[AX] = (cpu.r[AX] & 0xff00) | 2; break;
    case 0x2a: cpu.r[CX] = 1993; cpu.r[DX] = 0x0101; break;
    case 0x2c: cpu.r[CX] = 0; cpu.r[DX] = 0; break;
    case 0x3e: { u16 h = cpu.r[BX]; if (h < 32 && files[h]) { fclose(files[h]); files[h] = 0; } cpu.flags &= ~F_CF; break; }
    case 0x4c: fprintf(stderr, "DOS exit %d\n", cpu.r[AX] & 0xff); exit(cpu.r[AX] & 0xff);
    case 0x40: { u16 h = cpu.r[BX]; u32 b = cpu.base[DS] + cpu.r[DX]; if (h == 1 || h == 2) fwrite(mem + b, 1, cpu.r[CX], stderr); cpu.r[AX] = cpu.r[CX]; cpu.flags &= ~F_CF; break; }
    case 0x35: cpu.r[BX] = 0; setseg(ES, 0); break; case 0x25: break;
    default: if (verbose) fprintf(stderr, "int21 AH=%02x unhandled\n", ah); cpu.flags &= ~F_CF; break;
    }
}
API(k_DOS3Call) { /* registers are intact (thunk called via far call) */ dos_int21(); }

/* USER */
API(u_MessageBox) { char t[512], c[256]; cstr(FP(6), t, 512); cstr(FP(2), c, 256); fprintf(stderr, "MessageBox[%s]: %s\n", c, t); RET(1); }
API(u_InitApp) { RET(1); }
API(u_PostQuitMessage) { post_msg(curtask, 0, 0x12, A16(0), 0); }
API(u_Zero) { RET(0); }
API(u_RegisterClass) { u32 wc = FP(0); WClass *c = &classes[nclasses++]; c->wndproc = rw(wc + 2) | ((u32)rw(wc + 4) << 16); c->hinst = rw(wc + 10);
    cstr(lin(rw(wc + 24), rw(wc + 22)), c->name, 64); RET((u16)(0xc000 + nclasses)); }
API(u_UnregisterClass) { RET(1); }
static u16 next_hwnd = 0x100;
API(u_CreateWindow) { char cls[64]; cstr(FP(26), cls, 64); int i; WClass *c = 0;
    for (i = 0; i < nclasses; i++) if (!strcasecmp(classes[i].name, cls)) c = &classes[i];
    if (!c) { fprintf(stderr, "CreateWindow: no class %s\n", cls); RET(0); return; }
    Wnd *w = &wnds[nwnds++]; w->hwnd = next_hwnd; next_hwnd += 4; w->wndproc = c->wndproc; w->task = curtask; w->native = 0; strcpy(w->cls, cls);
    u16 h = w->hwnd;
    /* CREATESTRUCT on stack: lpCreateParams, hInstance, hMenu, hwndParent, cy, cx, y, x, style, lpszName, lpszClass */
    u16 savesp = cpu.r[SP];
    cpu.r[SP] -= 0x40; u32 cs = cpu.base[SS] + cpu.r[SP];
    ww(cs + 0, A16(0)); ww(cs + 2, A16(2)); ww(cs + 4, A16(4)); ww(cs + 6, A16(6)); ww(cs + 8, A16(8));
    ww(cs + 10, A16(10)); ww(cs + 12, A16(12)); ww(cs + 14, A16(14)); ww(cs + 16, A16(16)); ww(cs + 18, A16(18)); ww(cs + 20, A16(20));
    ww(cs + 22, A16(22)); ww(cs + 24, A16(24)); ww(cs + 26, A16(26)); ww(cs + 28, A16(28));
    u32 lp = ((u32)cpu.s[SS] << 16) | cpu.r[SP];
    u16 sp2 = cpu.r[SP];
    send_msg(h, 0x81, 0, lp); /* WM_NCCREATE */
    cpu.r[SP] = sp2;
    u32 r = send_msg(h, 0x01, 0, lp); /* WM_CREATE */
    cpu.r[SP] = savesp;
    if ((s16)r == -1) { RET(0); return; }
    RET(h); }
API(u_ShowWindow) { RET(0); }
API(u_UpdateWindow) { RET(0); }
API(u_DefWindowProc) { u16 msg = A16(6); RET(msg == 0x81 ? 1 : 0); RET32(msg == 0x81 ? 1 : 0); }
static int msg_match(Msg *m, u16 hwnd, u16 lo, u16 hi) { if (hwnd && m->hwnd != hwnd) return 0; if (lo || hi) { if (m->msg < lo || m->msg > hi) return 0; } return 1; }
static void write_msg(u32 p, Msg *m) { ww(p, m->hwnd); ww(p + 2, m->msg); ww(p + 4, m->wp); ww(p + 6, (u16)m->lp); ww(p + 8, (u16)(m->lp >> 16)); ww(p + 10, (u16)m->time); ww(p + 12, (u16)(m->time >> 16)); ww(p + 14, 0); ww(p + 16, 0); }
static int take_msg(Task *t, u16 hwnd, u16 lo, u16 hi, int remove, Msg *out) {
    int i; for (i = 0; i < t->nq; i++) { Msg *m = &t->q[(t->qh + i) % QMAX];
        if (msg_match(m, hwnd, lo, hi)) { *out = *m; if (remove) { int j; for (j = i; j > 0; j--) t->q[(t->qh + j) % QMAX] = t->q[(t->qh + j - 1) % QMAX]; t->qh = (t->qh + 1) % QMAX; t->nq--; } return 1; } }
    return 0; }
API(u_GetMessage) { u32 p = FP(6); u16 hwnd = A16(4), lo = A16(2), hi = A16(0); Task *t = &tasks[curtask]; Msg m;
    if (take_msg(t, hwnd, lo, hi, 1, &m)) { write_msg(p, &m); RET(m.msg != 0x12); return; }
    /* block: re-execute the call when resumed */
    t->waiting_msg = 1; api_blocked = 1; }
API(u_PeekMessage) { u32 p = FP(8); u16 hwnd = A16(6), lo = A16(4), hi = A16(2), fl = A16(0); Task *t = &tasks[curtask]; Msg m;
    if (take_msg(t, hwnd, lo, hi, fl & 1, &m)) { write_msg(p, &m); RET(1); return; }
    if (!(fl & 2)) yield_others();
    if (take_msg(t, hwnd, lo, hi, fl & 1, &m)) { write_msg(p, &m); RET(1); return; }
    RET(0); }
API(u_PostMessage) { u16 hwnd = A16(8), msg = A16(6), wp = A16(4); u32 lp = A32(0); Wnd *w = findwnd(hwnd);
    if (verbose > 1) fprintf(stderr, "PostMessage %x %x %x %x\n", hwnd, msg, wp, lp);
    if (!w) { RET(0); return; } post_msg(w->task, hwnd, msg, wp, lp); RET(1); }
API(u_SendMessage) { u16 hwnd = A16(8), msg = A16(6), wp = A16(4); u32 lp = A32(0);
    if (verbose > 1) fprintf(stderr, "SendMessage %x %x %x %x\n", hwnd, msg, wp, lp);
    /* pop our frame first so the callee runs with a clean stack */
    u16 ip = pop16(); u16 cs = pop16(); cpu.r[SP] += 10; cpu.ip = ip; setseg(CS, cs);
    u32 r = send_msg(hwnd, msg, wp, lp); RET32(r); cur_api_bytes = -1; }
API(u_TranslateMessage) { RET(0); }
API(u_DispatchMessage) { u32 p = FP(0); u16 hwnd = rw(p), msg = rw(p + 2), wp = rw(p + 4); u32 lp = rw(p + 6) | ((u32)rw(p + 8) << 16);
    u16 ip = pop16(); u16 cs = pop16(); cpu.r[SP] += 4; cpu.ip = ip; setseg(CS, cs);
    u32 r = send_msg(hwnd, msg, wp, lp); RET32(r); cur_api_bytes = -1; }
API(u_RegisterWindowMessage) { char s[64]; cstr(FP(0), s, 64); int i; for (i = 0; i < nregmsgs; i++) if (!strcasecmp(regmsgs[i], s)) { RET((u16)(0xc100 + i)); return; }
    strcpy(regmsgs[nregmsgs], s); RET((u16)(0xc100 + nregmsgs++)); }
API(u_WaitMessage) { yield_others(); RET(0); }
static int do_wsprintf(char *out, const char *fmt, u32 argp) {
    char *o = out; while (*fmt) {
        if (*fmt != '%') { *o++ = *fmt++; continue; }
        fmt++; char spec[32]; int si = 0; spec[si++] = '%';
        while (strchr("-+ #0123456789.", *fmt)) spec[si++] = *fmt++;
        int lng = 0; if (*fmt == 'l') { lng = 1; fmt++; }
        char c = *fmt++;
        if (c == 's') { u32 p = lin(rw(argp + 2), rw(argp)); argp += 4; char tmp[512]; cstr(p, tmp, 512); spec[si++] = 's'; spec[si] = 0; o += sprintf(o, spec, tmp); }
        else if (c == 'c') { spec[si++] = 'c'; spec[si] = 0; o += sprintf(o, spec, rw(argp) & 0xff); argp += 2; }
        else if (c == '%') *o++ = '%';
        else { long v; if (lng) { v = (long)(s32)(rw(argp) | ((u32)rw(argp + 2) << 16)); argp += 4; } else { v = (c == 'd' || c == 'i') ? (s16)rw(argp) : rw(argp); argp += 2; }
            spec[si++] = 'l'; spec[si++] = c == 'i' ? 'd' : c; spec[si] = 0;
            if (c == 'u' || c == 'x' || c == 'X') o += sprintf(o, spec, lng ? (unsigned long)(u32)v : (unsigned long)(u16)v); else o += sprintf(o, spec, v); }
    }
    *o = 0; return (int)(o - out);
}
API(u_wsprintf) { u32 dst = FP(0); char fmt[512]; cstr(FP(4), fmt, 512); char out[1024];
    int n = do_wsprintf(out, fmt, cpu.base[SS] + (u16)(cpu.r[SP] + 4 + 8)); memcpy(mem + dst, out, n + 1); RET((u16)n); cur_api_bytes = 0; }
API(u_lstrcmp) { u32 a = FP(4), b = FP(0); char x[1024], y[1024]; cstr(a, x, 1024); cstr(b, y, 1024); int r = strcmp(x, y); RET((u16)(r < 0 ? -1 : r > 0)); }
API(u_AnsiUpper) { u32 v = A32(0); if ((v >> 16) == 0) { RET32((u32)toupper(v & 0xff)); return; } u32 p = FP(0); while (mem[p]) { mem[p] = (u8)toupper(mem[p]); p++; } RET32(v); }

/* MMSYSTEM */
typedef struct { u16 hwnd; u32 cb; int open; u16 h; } WaveDev;
static WaveDev wdev;
API(m_waveOutGetNumDevs) { RET(1); }
API(m_waveOutGetDevCaps) { u16 id = A16(6); u32 p = FP(2); u16 sz = A16(0); (void)id; u8 caps[52]; memset(caps, 0, sizeof caps);
    caps[0] = 1; caps[2] = 1; caps[4] = 0; caps[5] = 1; strcpy((char *)caps + 6, "Oracle Wave"); caps[38] = 0xff; caps[39] = 0x0f; caps[42] = 2; caps[44] = getenv("NOHWVOL") ? 0 : 0x0c;
    memcpy(mem + p, caps, sz > 52 ? 52 : sz); RET(0); }
API(m_waveOutOpen) { u32 ph = FP(18); u16 id = A16(16); u32 fmt = FP(12); u32 cb = A32(8); u32 fl = A32(0); (void)id;
    int ch = rw(fmt + 2); u32 rate = rw(fmt + 4) | ((u32)rw(fmt + 6) << 16); int bits = rw(fmt + 14);
    if (verbose) fprintf(stderr, "waveOutOpen tag=%d ch=%d rate=%u bits=%d flags=%x cb=%x\n", rw(fmt), ch, rate, bits, fl, cb);
    if (fl & 1) { RET(0); return; }
    wav_rate = rate; wav_bits = bits; wav_ch = ch;
    wdev.open = 1; wdev.h = 0x7777; wdev.cb = cb; wdev.hwnd = (u16)cb;
    if (ph) ww(ph, wdev.h);
    if ((fl & 0x70000) == 0x10000) { Wnd *w = findwnd(wdev.hwnd); if (w) post_msg(w->task, wdev.hwnd, 0x3bb, wdev.h, 0); }
    RET(0); }
API(m_waveOutClose) { if (wdev.open) { Wnd *w = findwnd(wdev.hwnd); if (w) post_msg(w->task, wdev.hwnd, 0x3bc, wdev.h, 0); } wdev.open = 0; RET(0); }
API(m_waveOutPrepareHeader) { u32 h = FP(2); ww(h + 16, rw(h + 16) | 2); RET(0); }
API(m_waveOutUnprepareHeader) { u32 h = FP(2); ww(h + 16, rw(h + 16) & ~2); RET(0); }
static int paused; static Msg pending_done[16]; static int npending;
API(m_waveOutWrite) { u32 hdrfar = A32(2); u32 h = FP(2); u32 data = lin(rw(h + 2), rw(h)); u32 len = rw(h + 4) | ((u32)rw(h + 6) << 16);
    if (verbose > 1) fprintf(stderr, "waveOutWrite %u bytes\n", len);
    if (wavout) fwrite(mem + data, 1, len, wavout); wav_total += len;
    ww(h + 16, (rw(h + 16) | 1) & ~0x10); /* WHDR_DONE */
    Wnd *w = findwnd(wdev.hwnd);
    if (w) { if (paused) { Msg *m = &pending_done[npending++]; m->hwnd = wdev.hwnd; m->msg = 0x3bd; m->wp = wdev.h; m->lp = hdrfar; }
             else post_msg(w->task, wdev.hwnd, 0x3bd, wdev.h, hdrfar); }
    vtime += (u32)((unsigned long long)len * 1000 / (wav_rate * (wav_bits / 8) * wav_ch));
    RET(0); }
API(m_waveOutPause) { paused = 1; RET(0); }
API(m_waveOutRestart) { int i; paused = 0; Wnd *w = findwnd(wdev.hwnd); for (i = 0; i < npending; i++) if (w) post_msg(w->task, pending_done[i].hwnd, pending_done[i].msg, pending_done[i].wp, pending_done[i].lp); npending = 0; RET(0); }
API(m_waveOutReset) { m_waveOutRestart(); RET(0); }
API(m_waveOutGetVolume) { u32 p = FP(0); if (p) { ww(p, 0xffff); ww(p + 2, 0xffff); } RET(0); }
API(m_waveOutSetVolume) { RET(0); }
API(m_waveOutGetID) { u32 p = FP(0); if (p) ww(p, 0); RET(0); }
API(m_timeGetTime) { RET32(vtime); }
API(m_timeGetDevCaps) { u32 p = FP(2); ww(p, 1); ww(p + 2, 65535); RET(0); }
API(m_timeBeginPeriod) { RET(0); }
API(m_timeEndPeriod) { RET(0); }
API(m_timeSetEvent) { u16 delay = A16(12), resn = A16(10); u32 cb = A32(6); u32 user = A32(2); u16 fl = A16(0); (void)resn; int i;
    for (i = 0; i < 32; i++) if (!timers[i].active) break;
    Timer *t = &timers[i]; t->active = 1; t->due = vtime + delay; t->cb = cb; t->user = user; t->period = (fl & 1) ? delay : 0; t->id = (u16)(i + 1);
    if (verbose > 1) fprintf(stderr, "timeSetEvent delay=%d\n", delay);
    RET(t->id); }
API(m_timeKillEvent) { u16 id = A16(0); if (id && id <= 32) timers[id - 1].active = 0; RET(0); }

static const Api apitab[] = {
    {"KERNEL", 1, "FatalExit", k_FatalExit, 2}, {"KERNEL", 3, "GetVersion", k_GetVersion, 0}, {"KERNEL", 4, "LocalInit", k_LocalInit, 6},
    {"KERNEL", 5, "LocalAlloc", k_LocalAlloc, 4}, {"KERNEL", 6, "LocalReAlloc", k_LocalReAlloc, 6}, {"KERNEL", 7, "LocalFree", k_LocalFree, 2},
    {"KERNEL", 10, "LocalSize", k_LocalSize, 2}, {"KERNEL", 15, "GlobalAlloc", k_GlobalAlloc, 6}, {"KERNEL", 16, "GlobalReAlloc", k_GlobalReAlloc, 8},
    {"KERNEL", 17, "GlobalFree", k_GlobalFree, 2}, {"KERNEL", 18, "GlobalLock", k_GlobalLock, 2}, {"KERNEL", 19, "GlobalUnlock", k_GlobalUnlock, 2},
    {"KERNEL", 20, "GlobalSize", k_GlobalSize, 2}, {"KERNEL", 21, "GlobalHandle", k_GlobalHandle, 2}, {"KERNEL", 23, "LockSegment", k_LockSegment, 2},
    {"KERNEL", 24, "UnlockSegment", k_UnlockSegment, 2}, {"KERNEL", 30, "WaitEvent", k_WaitEvent, 2}, {"KERNEL", 48, "GetModuleUsage", k_GetModuleUsage, 2},
    {"KERNEL", 49, "GetModuleFileName", k_GetModuleFileName, 8}, {"KERNEL", 56, "GetInstanceData", k_GetInstanceData, 6},
    {"KERNEL", 60, "FindResource", k_FindResource, 10}, {"KERNEL", 61, "LoadResource", k_LoadResource, 4}, {"KERNEL", 62, "LockResource", k_LockResource, 2},
    {"KERNEL", 63, "FreeResource", k_FreeResource, 2}, {"KERNEL", 74, "OpenFile", k_OpenFile, 10}, {"KERNEL", 81, "_lclose", k__lclose, 2},
    {"KERNEL", 82, "_lread", k__lread, 8}, {"KERNEL", 84, "_llseek", k__llseek, 8}, {"KERNEL", 86, "_lwrite", k__lwrite, 8},
    {"KERNEL", 88, "lstrcpy", k_lstrcpy, 8}, {"KERNEL", 90, "lstrlen", k_lstrlen, 4}, {"KERNEL", 91, "InitTask", k_InitTask, 0},
    {"KERNEL", 95, "LoadLibrary", k_LoadLibrary, 4}, {"KERNEL", 96, "FreeLibrary", k_FreeLibrary, 2}, {"KERNEL", 102, "DOS3Call", k_DOS3Call, 0},
    {"KERNEL", 131, "GetDOSEnvironment", k_GetDOSEnvironment, 0}, {"KERNEL", 137, "FatalAppExit", k_FatalAppExit, 6}, {"KERNEL", 166, "WinExec", k_WinExec, 6},
    {"USER", 1, "MessageBox", u_MessageBox, 12}, {"USER", 5, "InitApp", u_InitApp, 2}, {"USER", 6, "PostQuitMessage", u_PostQuitMessage, 2},
    {"USER", 23, "GetFocus", u_Zero, 0}, {"USER", 60, "GetActiveWindow", u_Zero, 0}, {"USER", 41, "CreateWindow", u_CreateWindow, 30},
    {"USER", 42, "ShowWindow", u_ShowWindow, 4}, {"USER", 57, "RegisterClass", u_RegisterClass, 4}, {"USER", 107, "DefWindowProc", u_DefWindowProc, 10},
    {"USER", 108, "GetMessage", u_GetMessage, 10}, {"USER", 109, "PeekMessage", u_PeekMessage, 12}, {"USER", 110, "PostMessage", u_PostMessage, 10},
    {"USER", 111, "SendMessage", u_SendMessage, 10}, {"USER", 112, "WaitMessage", u_WaitMessage, 0}, {"USER", 113, "TranslateMessage", u_TranslateMessage, 4},
    {"USER", 114, "DispatchMessage", u_DispatchMessage, 4}, {"USER", 118, "RegisterWindowMessage", u_RegisterWindowMessage, 4},
    {"USER", 124, "UpdateWindow", u_UpdateWindow, 2}, {"USER", 403, "UnregisterClass", u_UnregisterClass, 6}, {"USER", 420, "wsprintf", u_wsprintf, 0},
    {"USER", 430, "lstrcmp", u_lstrcmp, 8}, {"USER", 431, "AnsiUpper", u_AnsiUpper, 4},
    {"MMSYSTEM", 401, "waveOutGetNumDevs", m_waveOutGetNumDevs, 0}, {"MMSYSTEM", 402, "waveOutGetDevCaps", m_waveOutGetDevCaps, 8},
    {"MMSYSTEM", 404, "waveOutOpen", m_waveOutOpen, 20}, {"MMSYSTEM", 405, "waveOutClose", m_waveOutClose, 2},
    {"MMSYSTEM", 406, "waveOutPrepareHeader", m_waveOutPrepareHeader, 8}, {"MMSYSTEM", 407, "waveOutUnprepareHeader", m_waveOutUnprepareHeader, 8},
    {"MMSYSTEM", 408, "waveOutWrite", m_waveOutWrite, 8}, {"MMSYSTEM", 409, "waveOutPause", m_waveOutPause, 2}, {"MMSYSTEM", 410, "waveOutRestart", m_waveOutRestart, 2},
    {"MMSYSTEM", 411, "waveOutReset", m_waveOutReset, 2}, {"MMSYSTEM", 415, "waveOutGetVolume", m_waveOutGetVolume, 6}, {"MMSYSTEM", 416, "waveOutSetVolume", m_waveOutSetVolume, 6},
    {"MMSYSTEM", 420, "waveOutGetID", m_waveOutGetID, 6}, {"MMSYSTEM", 602, "timeSetEvent", m_timeSetEvent, 14}, {"MMSYSTEM", 603, "timeKillEvent", m_timeKillEvent, 2},
    {"MMSYSTEM", 604, "timeGetDevCaps", m_timeGetDevCaps, 6}, {"MMSYSTEM", 605, "timeBeginPeriod", m_timeBeginPeriod, 2}, {"MMSYSTEM", 606, "timeEndPeriod", m_timeEndPeriod, 2},
    {"MMSYSTEM", 607, "timeGetTime", m_timeGetTime, 0},
    {0, 0, 0, 0, 0}
};
static u16 thunk_for(const char *mod, int ord, const char *name) {
    int i;
    for (i = 0; i < nthunks; i++) if (!strcmp(thunks[i].mod, mod) && thunks[i].ord == ord) return (u16)(i * 4);
    for (i = 0; apitab[i].mod; i++) if (!strcmp(apitab[i].mod, mod) && apitab[i].ord == ord) break;
    Api *t = &thunks[nthunks]; *t = apitab[i];
    if (!apitab[i].mod) { t->mod = strdup(mod); t->ord = ord; t->name = strdup(name ? name : "?"); t->fn = 0; }
    return (u16)(nthunks++ * 4);
}
static Api *lastapi;
static int thunk_dispatch(u16 ip) {
    if (ip == RET_THUNK) return 1;
    Api *t = &thunks[ip / 4]; lastapi = t;
    if (!t->fn) { fprintf(stderr, "unimplemented API %s.%d (%s)\n", t->mod, t->ord, t->name); exit(13); }
    if (verbose > 2) fprintf(stderr, "[%d] %s.%s\n", curtask, t->mod, t->name);
    cur_api_bytes = t->argbytes; api_blocked = 0;
    t->fn();
    if (api_blocked) return 1; /* leave CS:IP at thunk; re-executed on resume */
    if (cur_api_bytes >= 0) retf_n(cur_api_bytes);
    return 0;
}
void win16_init(void) {
    mem = calloc(1, MEMSIZE);
    u32 tb = lalloc(0x10000); THUNK_SEL = alloc_sel(tb, 0xffff, 1);
    thunk_handler = thunk_dispatch;
    u32 pb = lalloc(256); psp_sel = alloc_sel(pb, 255, 0); mem[pb] = 0xcd; mem[pb + 1] = 0x20; mem[pb + 0x80] = 0; mem[pb + 0x81] = 0x0d;
}
u16 create_native_window(int task) { Wnd *w = &wnds[nwnds++]; w->hwnd = next_hwnd; next_hwnd += 4; w->native = 1; w->task = task; return w->hwnd; }

void dump_last_api(void){ if (lastapi) fprintf(stderr, "last API: %s.%s\n", lastapi->mod, lastapi->name); }
