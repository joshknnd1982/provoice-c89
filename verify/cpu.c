/* Minimal 80286 real/protected-ish interpreter for Win16 user code (no protection checks). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cpu.h"

u8 *mem;
CPU cpu;
Desc ldt[MAXSEL];
u16 THUNK_SEL;
int (*thunk_handler)(u16 ip);
volatile int cpu_stop;
unsigned long long icount;
u32 watch_addr = 0xffffffff; int watch405c; u16 spch_cs;
void watch_hit(u32 a, u8 v){ fprintf(stderr, "  write %02x(%c) to watch by %04x:%04x\n", v, v>=32&&v<127?v:'.', cpu.s[CS], cpu.ip); }
int trace;
static int nextsel = 2;

u32 selbase(u16 sel) {
    int i = sel >> 3;
    if (sel == 0) return NULLSEG_BASE; /* null selector: any access faults */
    if (!ldt[i].used) { extern void dump_last_api(void); fprintf(stderr, "bad selector %04x at %04x:%04x\n", sel, cpu.s[CS], cpu.ip); dump_last_api(); exit(3); }
    return ldt[i].base;
}
void setseg(int s, u16 sel) { cpu.s[s] = sel; cpu.base[s] = sel ? selbase(sel) : NULLSEG_BASE; }
extern FILE *wavout;
void gp_fault(u32 a) { fprintf(stderr, "GP fault (null selector access) at %04x:%04x\n", cpu.s[CS], cpu.ip); if (wavout) fclose(wavout); exit(99); }
u16 alloc_sel(u32 base, u32 limit, int code) {
    int i = nextsel++;
    ldt[i].base = base; ldt[i].limit = limit; ldt[i].used = 1; ldt[i].code = code;
    return (u16)((i << 3) | 7);
}
u16 alloc_sel_range(int n) { u16 s = (u16)((nextsel << 3) | 7); int k; for (k = 0; k < n; k++) { ldt[nextsel+k].used = 1; } nextsel += n; return s; }

#define R8(i) (((i)&4) ? ((u8*)&cpu.r[(i)&3])[1] : ((u8*)&cpu.r[(i)&3])[0])
static inline u8 getr8(int i){ return (i&4) ? (u8)(cpu.r[i&3]>>8) : (u8)cpu.r[i&3]; }
static inline void setr8(int i,u8 v){ if(i&4) cpu.r[i&3]=(cpu.r[i&3]&0xff)|(v<<8); else cpu.r[i&3]=(cpu.r[i&3]&0xff00)|v; }

static int segov; /* -1 none */
static int rep; /* 0, 0xf2, 0xf3 */

static inline u8 fetch8(void){ u8 v = rb(cpu.base[CS] + cpu.ip); cpu.ip++; return v; }
static inline u16 fetch16(void){ u16 v = rw(cpu.base[CS] + cpu.ip); cpu.ip += 2; return v; }

void push16(u16 v){ cpu.r[SP]-=2; ww(cpu.base[SS]+cpu.r[SP], v); }
u16 pop16(void){ u16 v = rw(cpu.base[SS]+cpu.r[SP]); cpu.r[SP]+=2; return v; }

/* modrm decode */
static int mod_, reg_, rm_; static u32 ea; static u16 eaoff; static int easeg;
static void decode_modrm(void) {
    u8 m = fetch8(); mod_ = m >> 6; reg_ = (m >> 3) & 7; rm_ = m & 7;
    if (mod_ == 3) return;
    u16 off = 0; int seg = DS;
    switch (rm_) {
    case 0: off = cpu.r[BX] + cpu.r[SI]; break;
    case 1: off = cpu.r[BX] + cpu.r[DI]; break;
    case 2: off = cpu.r[BP] + cpu.r[SI]; seg = SS; break;
    case 3: off = cpu.r[BP] + cpu.r[DI]; seg = SS; break;
    case 4: off = cpu.r[SI]; break;
    case 5: off = cpu.r[DI]; break;
    case 6: if (mod_ == 0) off = fetch16(); else { off = cpu.r[BP]; seg = SS; } break;
    case 7: off = cpu.r[BX]; break;
    }
    if (mod_ == 1) off += (u16)(s16)(int8_t)fetch8();
    else if (mod_ == 2) off += fetch16();
    if (segov >= 0) seg = segov;
    eaoff = off; easeg = seg; ea = cpu.base[seg] + off;
}
static inline u8 rm8(void){ return mod_==3 ? getr8(rm_) : rb(ea); }
static inline u16 rm16(void){ return mod_==3 ? cpu.r[rm_] : rw(ea); }
static inline void wrm8(u8 v){ if(mod_==3) setr8(rm_,v); else wb(ea,v); }
static inline void wrm16(u16 v){ if(mod_==3) cpu.r[rm_]=v; else ww(ea,v); }

static const u8 parity_tab[256] = {
#define P2(n) n, n^1, n^1, n
#define P4(n) P2(n), P2(n^1), P2(n^1), P2(n)
#define P6(n) P4(n), P4(n^1), P4(n^1), P4(n)
    P6(1), P6(0), P6(0), P6(1)
};
static inline void setf(u16 mask, int c){ if(c) cpu.flags|=mask; else cpu.flags&=~mask; }
static inline void szp8(u8 r){ setf(F_ZF,r==0); setf(F_SF,r&0x80); setf(F_PF,parity_tab[r]); }
static inline void szp16(u16 r){ setf(F_ZF,r==0); setf(F_SF,r&0x8000); setf(F_PF,parity_tab[r&0xff]); }

static u16 alu(int op, u16 a, u16 b, int w) {
    u32 r; u32 mask = w ? 0xffff : 0xff; u32 sb = w ? 0x8000 : 0x80; int cf = cpu.flags & F_CF;
    switch (op) {
    case 0: r = a + b; setf(F_CF, r > mask); setf(F_OF, ((a ^ r) & (b ^ r) & sb) != 0); setf(F_AF, ((a ^ b ^ r) & 0x10) != 0); break;
    case 1: r = a | b; cpu.flags &= ~(F_CF|F_OF|F_AF); break;
    case 2: r = a + b + cf; setf(F_CF, r > mask); setf(F_OF, ((a ^ r) & (b ^ r) & sb) != 0); setf(F_AF, ((a ^ b ^ r) & 0x10) != 0); break;
    case 3: r = a - b - cf; setf(F_CF, (u32)a < (u32)b + cf); setf(F_OF, ((a ^ b) & (a ^ r) & sb) != 0); setf(F_AF, ((a ^ b ^ r) & 0x10) != 0); break;
    case 4: r = a & b; cpu.flags &= ~(F_CF|F_OF|F_AF); break;
    case 5: case 7: r = a - b; setf(F_CF, a < b); setf(F_OF, ((a ^ b) & (a ^ r) & sb) != 0); setf(F_AF, ((a ^ b ^ r) & 0x10) != 0); break;
    case 6: r = a ^ b; cpu.flags &= ~(F_CF|F_OF|F_AF); break;
    default: r = 0;
    }
    r &= mask;
    if (w) szp16((u16)r); else szp8((u8)r);
    return (u16)r;
}
static u16 incdec(u16 a, int dec, int w) {
    u32 mask = w ? 0xffff : 0xff, sb = w ? 0x8000 : 0x80; u32 r;
    if (!dec) { r = (a + 1) & mask; setf(F_OF, r == sb); setf(F_AF, (r & 0xf) == 0); }
    else { r = (a - 1) & mask; setf(F_OF, r == sb - 1); setf(F_AF, (r & 0xf) == 0xf); }
    if (w) szp16((u16)r); else szp8((u8)r);
    return (u16)r;
}
static u16 shift(int op, u16 v, int cnt, int w) {
    u32 mask = w ? 0xffff : 0xff, sb = w ? 0x8000 : 0x80; int bits = w ? 16 : 8;
    cnt &= 0x1f;
    if (!cnt) return v;
    u32 r = v; int cf, i;
    switch (op) {
    case 0: for (i = 0; i < cnt; i++) { cf = (r & sb) != 0; r = ((r << 1) | cf) & mask; } setf(F_CF, r & 1); setf(F_OF, ((r & sb) != 0) ^ (r & 1)); return (u16)r;
    case 1: for (i = 0; i < cnt; i++) { cf = r & 1; r = (r >> 1) | (cf ? sb : 0); } setf(F_CF, (r & sb) != 0); setf(F_OF, ((r ^ (r << 1)) & sb) != 0); return (u16)r;
    case 2: for (i = 0; i < cnt; i++) { int c = (cpu.flags & F_CF) != 0; setf(F_CF, r & sb); r = ((r << 1) | c) & mask; } setf(F_OF, ((r & sb) != 0) ^ ((cpu.flags & F_CF) != 0)); return (u16)r;
    case 3: for (i = 0; i < cnt; i++) { int c = (cpu.flags & F_CF) != 0; setf(F_OF, ((r & sb) != 0) ^ c); setf(F_CF, r & 1); r = (r >> 1) | (c ? sb : 0); } return (u16)r;
    case 4: case 6:
        if (cnt > bits) { r = 0; setf(F_CF, 0); }
        else { setf(F_CF, (r >> (bits - cnt)) & 1); r = (r << cnt) & mask; }
        setf(F_OF, ((r & sb) != 0) ^ ((cpu.flags & F_CF) != 0)); break;
    case 5:
        if (cnt > bits) { r = 0; setf(F_CF, 0); }
        else { setf(F_CF, (r >> (cnt - 1)) & 1); setf(F_OF, (v & sb) != 0); r = r >> cnt; }
        if (cnt != 1) setf(F_OF, 0); else setf(F_OF, (v & sb) != 0);
        break;
    case 7: {
        s32 sv = w ? (s16)v : (int8_t)v;
        if (cnt >= bits) { setf(F_CF, sv < 0); sv = sv < 0 ? -1 : 0; }
        else { setf(F_CF, (sv >> (cnt - 1)) & 1); sv >>= cnt; }
        r = (u32)sv & mask; setf(F_OF, 0); break; }
    }
    if (w) szp16((u16)r); else szp8((u8)r);
    return (u16)r;
}
static int cond(int c) {
    int f = cpu.flags, r;
    switch (c >> 1) {
    case 0: r = f & F_OF; break;
    case 1: r = f & F_CF; break;
    case 2: r = f & F_ZF; break;
    case 3: r = (f & F_CF) || (f & F_ZF); break;
    case 4: r = f & F_SF; break;
    case 5: r = f & F_PF; break;
    case 6: r = ((f & F_SF) != 0) != ((f & F_OF) != 0); break;
    default: r = (f & F_ZF) || (((f & F_SF) != 0) != ((f & F_OF) != 0)); break;
    }
    r = r != 0;
    return (c & 1) ? !r : r;
}
static void farcall(u16 sel, u16 off) { push16(cpu.s[CS]); push16(cpu.ip); setseg(CS, sel); cpu.ip = off; }
static void interrupt(int n) {
    fprintf(stderr, "INT %02x at %04x:%04x AX=%04x\n", n, cpu.s[CS], cpu.ip, cpu.r[AX]);
    if (n == 0) { fprintf(stderr, "divide error\n"); exit(4); }
    exit(4);
}
extern void dos_int21(void);

static void string_op(u8 op) {
    int w = op & 1; int d = (cpu.flags & F_DF) ? -1 : 1; int sz = w ? 2 : 1;
    int sseg = segov >= 0 ? segov : DS;
    for (;;) {
        if (rep && cpu.r[CX] == 0) break;
        switch (op) {
        case 0xa4: case 0xa5: {
            u32 s = cpu.base[sseg] + cpu.r[SI], t = cpu.base[ES] + cpu.r[DI];
            if (w) ww(t, rw(s)); else wb(t, rb(s));
            cpu.r[SI] += d * sz; cpu.r[DI] += d * sz; break; }
        case 0xa6: case 0xa7: {
            u32 s = cpu.base[sseg] + cpu.r[SI], t = cpu.base[ES] + cpu.r[DI];
            if (w) alu(7, rw(s), rw(t), 1); else alu(7, rb(s), rb(t), 0);
            cpu.r[SI] += d * sz; cpu.r[DI] += d * sz; break; }
        case 0xaa: case 0xab: {
            u32 t = cpu.base[ES] + cpu.r[DI];
            if (w) ww(t, cpu.r[AX]); else wb(t, (u8)cpu.r[AX]);
            cpu.r[DI] += d * sz; break; }
        case 0xac: case 0xad: {
            u32 s = cpu.base[sseg] + cpu.r[SI];
            if (w) cpu.r[AX] = rw(s); else setr8(0, rb(s));
            cpu.r[SI] += d * sz; break; }
        case 0xae: case 0xaf: {
            u32 t = cpu.base[ES] + cpu.r[DI];
            if (w) alu(7, cpu.r[AX], rw(t), 1); else alu(7, cpu.r[AX] & 0xff, rb(t), 0);
            cpu.r[DI] += d * sz; break; }
        }
        if (!rep) break;
        cpu.r[CX]--;
        if ((op & 0xf6) == 0xa6) { /* cmps/scas */
            int z = (cpu.flags & F_ZF) != 0;
            if (rep == 0xf3 && !z) break;
            if (rep == 0xf2 && z) break;
        }
    }
}

void cpu_step(void) {
    u8 op;
    segov = -1; rep = 0;
    if (cpu.s[CS] == THUNK_SEL) { if (thunk_handler(cpu.ip)) cpu_stop = 1; return; }
    if (watch405c && cpu.s[CS] == spch_cs && cpu.ip == 0x405c) { u32 a = cpu.base[SS] + (u16)(cpu.r[SP] - 0x80); fprintf(stderr, "f_405c entry: last slot %08x = %02x\n", a, mem[a]); watch_addr = a; }
    icount++;
    if ((icount & 0x3ffffff) == 0 && getenv("PROFILE")) fprintf(stderr, "[prof] %llu %04x:%04x\n", icount, cpu.s[CS], cpu.ip);
    if (trace) fprintf(stderr, "%04x:%04x AX=%04x BX=%04x CX=%04x DX=%04x SI=%04x DI=%04x BP=%04x SP=%04x DS=%04x ES=%04x SS=%04x F=%04x\n",
        cpu.s[CS], cpu.ip, cpu.r[AX], cpu.r[BX], cpu.r[CX], cpu.r[DX], cpu.r[SI], cpu.r[DI], cpu.r[BP], cpu.r[SP], cpu.s[DS], cpu.s[ES], cpu.s[SS], cpu.flags);
again:
    op = fetch8();
    switch (op) {
    case 0x26: segov = ES; goto again;
    case 0x2e: segov = CS; goto again;
    case 0x36: segov = SS; goto again;
    case 0x3e: segov = DS; goto again;
    case 0xf0: goto again;
    case 0xf2: case 0xf3: rep = op; goto again;
    case 0x00: case 0x08: case 0x10: case 0x18: case 0x20: case 0x28: case 0x30: case 0x38: {
        decode_modrm(); u8 r = (u8)alu(op >> 3, rm8(), getr8(reg_), 0); if ((op >> 3) != 7) wrm8(r); break; }
    case 0x01: case 0x09: case 0x11: case 0x19: case 0x21: case 0x29: case 0x31: case 0x39: {
        decode_modrm(); u16 r = alu(op >> 3, rm16(), cpu.r[reg_], 1); if ((op >> 3) != 7) wrm16(r); break; }
    case 0x02: case 0x0a: case 0x12: case 0x1a: case 0x22: case 0x2a: case 0x32: case 0x3a: {
        decode_modrm(); u8 r = (u8)alu(op >> 3, getr8(reg_), rm8(), 0); if ((op >> 3) != 7) setr8(reg_, r); break; }
    case 0x03: case 0x0b: case 0x13: case 0x1b: case 0x23: case 0x2b: case 0x33: case 0x3b: {
        decode_modrm(); u16 r = alu(op >> 3, cpu.r[reg_], rm16(), 1); if ((op >> 3) != 7) cpu.r[reg_] = r; break; }
    case 0x04: case 0x0c: case 0x14: case 0x1c: case 0x24: case 0x2c: case 0x34: case 0x3c: {
        u8 r = (u8)alu(op >> 3, cpu.r[AX] & 0xff, fetch8(), 0); if ((op >> 3) != 7) setr8(0, r); break; }
    case 0x05: case 0x0d: case 0x15: case 0x1d: case 0x25: case 0x2d: case 0x35: case 0x3d: {
        u16 r = alu(op >> 3, cpu.r[AX], fetch16(), 1); if ((op >> 3) != 7) cpu.r[AX] = r; break; }
    case 0x06: push16(cpu.s[ES]); break;
    case 0x07: setseg(ES, pop16()); break;
    case 0x0e: push16(cpu.s[CS]); break;
    case 0x16: push16(cpu.s[SS]); break;
    case 0x17: setseg(SS, pop16()); break;
    case 0x1e: push16(cpu.s[DS]); break;
    case 0x1f: setseg(DS, pop16()); break;
    case 0x0f: {
        u8 op2 = fetch8();
        if (op2 == 0x02) { decode_modrm(); u16 s = rm16(); int i = s >> 3; if (ldt[i].used) { cpu.r[reg_] = ldt[i].code ? 0xfa00 : 0xf200; setf(F_ZF, 1); } else setf(F_ZF, 0); }
        else if (op2 == 0x03) { decode_modrm(); u16 s = rm16(); int i = s >> 3; if (ldt[i].used) { cpu.r[reg_] = (u16)(ldt[i].limit); setf(F_ZF, 1); } else setf(F_ZF, 0); }
        else { fprintf(stderr, "unimpl 0f %02x at %04x:%04x\n", op2, cpu.s[CS], cpu.ip); exit(5); }
        break; }
    case 0x27: { u8 al = cpu.r[AX] & 0xff; int cf = cpu.flags & F_CF;
        if ((al & 0xf) > 9 || (cpu.flags & F_AF)) { al += 6; cpu.flags |= F_AF; } else cpu.flags &= ~F_AF;
        if ((cpu.r[AX] & 0xff) > 0x99 || cf) { al += 0x60; cpu.flags |= F_CF; } else cpu.flags &= ~F_CF;
        setr8(0, al); szp8(al); break; }
    case 0x2f: { u8 al = cpu.r[AX] & 0xff; int cf = cpu.flags & F_CF; u8 old = al;
        if ((al & 0xf) > 9 || (cpu.flags & F_AF)) { al -= 6; cpu.flags |= F_AF; } else cpu.flags &= ~F_AF;
        if (old > 0x99 || cf) { al -= 0x60; cpu.flags |= F_CF; } else cpu.flags &= ~F_CF;
        setr8(0, al); szp8(al); break; }
    case 0x37: if ((cpu.r[AX] & 0xf) > 9 || (cpu.flags & F_AF)) { cpu.r[AX] += 0x106; cpu.flags |= F_AF | F_CF; } else cpu.flags &= ~(F_AF | F_CF); cpu.r[AX] &= 0xff0f; break;
    case 0x3f: if ((cpu.r[AX] & 0xf) > 9 || (cpu.flags & F_AF)) { cpu.r[AX] -= 6; cpu.r[AX] -= 0x100; cpu.flags |= F_AF | F_CF; } else cpu.flags &= ~(F_AF | F_CF); cpu.r[AX] &= 0xff0f; break;
    case 0x40: case 0x41: case 0x42: case 0x43: case 0x44: case 0x45: case 0x46: case 0x47: { int cf = cpu.flags & F_CF; cpu.r[op & 7] = incdec(cpu.r[op & 7], 0, 1); setf(F_CF, cf); break; }
    case 0x48: case 0x49: case 0x4a: case 0x4b: case 0x4c: case 0x4d: case 0x4e: case 0x4f: { int cf = cpu.flags & F_CF; cpu.r[op & 7] = incdec(cpu.r[op & 7], 1, 1); setf(F_CF, cf); break; }
    case 0x50: case 0x51: case 0x52: case 0x53: case 0x55: case 0x56: case 0x57: push16(cpu.r[op & 7]); break;
    case 0x54: { u16 v = cpu.r[SP]; push16(v); break; }
    case 0x58: case 0x59: case 0x5a: case 0x5b: case 0x5c: case 0x5d: case 0x5e: case 0x5f: cpu.r[op & 7] = pop16(); break;
    case 0x60: { u16 sp = cpu.r[SP]; push16(cpu.r[AX]); push16(cpu.r[CX]); push16(cpu.r[DX]); push16(cpu.r[BX]); push16(sp); push16(cpu.r[BP]); push16(cpu.r[SI]); push16(cpu.r[DI]); break; }
    case 0x61: cpu.r[DI] = pop16(); cpu.r[SI] = pop16(); cpu.r[BP] = pop16(); pop16(); cpu.r[BX] = pop16(); cpu.r[DX] = pop16(); cpu.r[CX] = pop16(); cpu.r[AX] = pop16(); break;
    case 0x68: push16(fetch16()); break;
    case 0x6a: push16((u16)(s16)(int8_t)fetch8()); break;
    case 0x69: case 0x6b: { decode_modrm(); s32 a = (s16)rm16(); s32 b = op == 0x69 ? (s16)fetch16() : (int8_t)fetch8(); s32 r = a * b; cpu.r[reg_] = (u16)r; setf(F_CF | F_OF, r != (s16)r); break; }
    case 0x70: case 0x71: case 0x72: case 0x73: case 0x74: case 0x75: case 0x76: case 0x77:
    case 0x78: case 0x79: case 0x7a: case 0x7b: case 0x7c: case 0x7d: case 0x7e: case 0x7f: { s16 d = (int8_t)fetch8(); if (cond(op & 15)) cpu.ip += d; break; }
    case 0x80: case 0x82: { decode_modrm(); u8 r = (u8)alu(reg_, rm8(), fetch8(), 0); if (reg_ != 7) wrm8(r); break; }
    case 0x81: { decode_modrm(); u16 r = alu(reg_, rm16(), fetch16(), 1); if (reg_ != 7) wrm16(r); break; }
    case 0x83: { decode_modrm(); u16 r = alu(reg_, rm16(), (u16)(s16)(int8_t)fetch8(), 1); if (reg_ != 7) wrm16(r); break; }
    case 0x84: decode_modrm(); alu(4, rm8(), getr8(reg_), 0); break;
    case 0x85: decode_modrm(); alu(4, rm16(), cpu.r[reg_], 1); break;
    case 0x86: { decode_modrm(); u8 t = rm8(); wrm8(getr8(reg_)); setr8(reg_, t); break; }
    case 0x87: { decode_modrm(); u16 t = rm16(); wrm16(cpu.r[reg_]); cpu.r[reg_] = t; break; }
    case 0x88: decode_modrm(); wrm8(getr8(reg_)); break;
    case 0x89: decode_modrm(); wrm16(cpu.r[reg_]); break;
    case 0x8a: decode_modrm(); setr8(reg_, rm8()); break;
    case 0x8b: decode_modrm(); cpu.r[reg_] = rm16(); break;
    case 0x8c: decode_modrm(); wrm16(cpu.s[reg_ & 3]); break;
    case 0x8d: decode_modrm(); cpu.r[reg_] = eaoff; break;
    case 0x8e: decode_modrm(); setseg(reg_ & 3, rm16()); break;
    case 0x8f: { u16 v = pop16(); decode_modrm(); wrm16(v); break; }
    case 0x90: break;
    case 0x91: case 0x92: case 0x93: case 0x94: case 0x95: case 0x96: case 0x97: { u16 t = cpu.r[AX]; cpu.r[AX] = cpu.r[op & 7]; cpu.r[op & 7] = t; break; }
    case 0x98: cpu.r[AX] = (u16)(s16)(int8_t)(cpu.r[AX] & 0xff); break;
    case 0x99: cpu.r[DX] = (cpu.r[AX] & 0x8000) ? 0xffff : 0; break;
    case 0x9a: { u16 off = fetch16(); u16 sel = fetch16(); farcall(sel, off); break; }
    case 0x9b: break;
    case 0x9c: push16(cpu.flags | 0xf002); break;
    case 0x9d: cpu.flags = (pop16() & 0x0fd5) | 2; break;
    case 0x9e: cpu.flags = (cpu.flags & 0xff00) | ((cpu.r[AX] >> 8) & 0xd5) | 2; break;
    case 0x9f: setr8(4, (u8)(cpu.flags | 2)); break;
    case 0xa0: { u16 o = fetch16(); setr8(0, rb(cpu.base[segov >= 0 ? segov : DS] + o)); break; }
    case 0xa1: { u16 o = fetch16(); cpu.r[AX] = rw(cpu.base[segov >= 0 ? segov : DS] + o); break; }
    case 0xa2: { u16 o = fetch16(); wb(cpu.base[segov >= 0 ? segov : DS] + o, (u8)cpu.r[AX]); break; }
    case 0xa3: { u16 o = fetch16(); ww(cpu.base[segov >= 0 ? segov : DS] + o, cpu.r[AX]); break; }
    case 0xa4: case 0xa5: case 0xa6: case 0xa7: case 0xaa: case 0xab: case 0xac: case 0xad: case 0xae: case 0xaf: string_op(op); break;
    case 0xa8: alu(4, cpu.r[AX] & 0xff, fetch8(), 0); break;
    case 0xa9: alu(4, cpu.r[AX], fetch16(), 1); break;
    case 0xb0: case 0xb1: case 0xb2: case 0xb3: case 0xb4: case 0xb5: case 0xb6: case 0xb7: setr8(op & 7, fetch8()); break;
    case 0xb8: case 0xb9: case 0xba: case 0xbb: case 0xbc: case 0xbd: case 0xbe: case 0xbf: cpu.r[op & 7] = fetch16(); break;
    case 0xc0: { decode_modrm(); u8 c = fetch8(); wrm8((u8)shift(reg_, rm8(), c, 0)); break; }
    case 0xc1: { decode_modrm(); u8 c = fetch8(); wrm16(shift(reg_, rm16(), c, 1)); break; }
    case 0xd0: decode_modrm(); wrm8((u8)shift(reg_, rm8(), 1, 0)); break;
    case 0xd1: decode_modrm(); wrm16(shift(reg_, rm16(), 1, 1)); break;
    case 0xd2: decode_modrm(); wrm8((u8)shift(reg_, rm8(), cpu.r[CX] & 0xff, 0)); break;
    case 0xd3: decode_modrm(); wrm16(shift(reg_, rm16(), cpu.r[CX] & 0xff, 1)); break;
    case 0xc2: { u16 n = fetch16(); cpu.ip = pop16(); cpu.r[SP] += n; break; }
    case 0xc3: cpu.ip = pop16(); break;
    case 0xc4: case 0xc5: { decode_modrm(); u16 o = rw(ea), s = rw(ea + 2); cpu.r[reg_] = o; setseg(op == 0xc4 ? ES : DS, s); break; }
    case 0xc6: decode_modrm(); wrm8(fetch8()); break;
    case 0xc7: decode_modrm(); wrm16(fetch16()); break;
    case 0xc8: { u16 sz = fetch16(); u8 lvl = fetch8() & 31; push16(cpu.r[BP]); u16 fp = cpu.r[SP];
        if (lvl) { int i; for (i = 1; i < lvl; i++) { cpu.r[BP] -= 2; push16(rw(cpu.base[SS] + cpu.r[BP])); } push16(fp); }
        cpu.r[BP] = fp; cpu.r[SP] -= sz; break; }
    case 0xc9: cpu.r[SP] = cpu.r[BP]; cpu.r[BP] = pop16(); break;
    case 0xca: { u16 n = fetch16(); u16 ip = pop16(); u16 cs = pop16(); cpu.r[SP] += n; cpu.ip = ip; setseg(CS, cs); break; }
    case 0xcb: { u16 ip = pop16(); u16 cs = pop16(); cpu.ip = ip; setseg(CS, cs); break; }
    case 0xcc: break; /* no debugger: Win3.1 ignores INT3 */
    case 0xcd: { u8 n = fetch8(); if (n == 0x21) dos_int21(); else interrupt(n); break; }
    case 0xcf: { u16 ip = pop16(); u16 cs = pop16(); cpu.flags = pop16(); cpu.ip = ip; setseg(CS, cs); break; }
    case 0xd4: { u8 b = fetch8(); u8 al = cpu.r[AX] & 0xff; if (!b) interrupt(0); setr8(4, al / b); setr8(0, al % b); szp8(al % b); break; }
    case 0xd5: { u8 b = fetch8(); u8 al = (u8)((cpu.r[AX] & 0xff) + (cpu.r[AX] >> 8) * b); cpu.r[AX] = al; szp8(al); break; }
    case 0xd7: setr8(0, rb(cpu.base[segov >= 0 ? segov : DS] + (u16)(cpu.r[BX] + (cpu.r[AX] & 0xff)))); break;
    case 0xe0: case 0xe1: case 0xe2: { s16 d = (int8_t)fetch8(); cpu.r[CX]--; int z = (cpu.flags & F_ZF) != 0;
        if (cpu.r[CX] && (op == 0xe2 || (op == 0xe1 && z) || (op == 0xe0 && !z))) cpu.ip += d; break; }
    case 0xe3: { s16 d = (int8_t)fetch8(); if (!cpu.r[CX]) cpu.ip += d; break; }
    case 0xe8: { s16 d = (s16)fetch16(); push16(cpu.ip); cpu.ip += d; break; }
    case 0xe9: { s16 d = (s16)fetch16(); cpu.ip += d; break; }
    case 0xea: { u16 off = fetch16(); u16 sel = fetch16(); cpu.ip = off; setseg(CS, sel); break; }
    case 0xeb: { s16 d = (int8_t)fetch8(); cpu.ip += d; break; }
    case 0xe4: case 0xe5: case 0xe6: case 0xe7: case 0xec: case 0xed: case 0xee: case 0xef:
        fprintf(stderr, "I/O at %04x:%04x\n", cpu.s[CS], cpu.ip); exit(6);
    case 0xf4: fprintf(stderr, "HLT\n"); exit(7);
    case 0xf5: cpu.flags ^= F_CF; break;
    case 0xf6: { decode_modrm(); u8 v = rm8();
        switch (reg_) {
        case 0: case 1: alu(4, v, fetch8(), 0); break;
        case 2: wrm8(~v); break;
        case 3: { u8 r = (u8)alu(5, 0, v, 0); wrm8(r); setf(F_CF, v != 0); break; }
        case 4: { u16 r = (u16)((cpu.r[AX] & 0xff) * v); cpu.r[AX] = r; setf(F_CF | F_OF, r >> 8); break; }
        case 5: { s16 r = (s16)((int8_t)(cpu.r[AX] & 0xff) * (int8_t)v); cpu.r[AX] = (u16)r; setf(F_CF | F_OF, r != (int8_t)r); break; }
        case 6: { u16 a = cpu.r[AX]; if (!v || a / v > 0xff) interrupt(0); cpu.r[AX] = (u16)(((a % v) << 8) | (a / v)); break; }
        case 7: { s16 a = (s16)cpu.r[AX]; int8_t b = (int8_t)v; if (!b) interrupt(0); int q = a / b, rr = a % b; if (q > 127 || q < -128) interrupt(0); cpu.r[AX] = (u16)(((rr & 0xff) << 8) | (q & 0xff)); break; }
        } break; }
    case 0xf7: { decode_modrm(); u16 v = rm16();
        switch (reg_) {
        case 0: case 1: alu(4, v, fetch16(), 1); break;
        case 2: wrm16(~v); break;
        case 3: { u16 r = alu(5, 0, v, 1); wrm16(r); setf(F_CF, v != 0); break; }
        case 4: { u32 r = (u32)cpu.r[AX] * v; cpu.r[AX] = (u16)r; cpu.r[DX] = (u16)(r >> 16); setf(F_CF | F_OF, cpu.r[DX] != 0); break; }
        case 5: { s32 r = (s32)(s16)cpu.r[AX] * (s16)v; cpu.r[AX] = (u16)r; cpu.r[DX] = (u16)((u32)r >> 16); setf(F_CF | F_OF, r != (s16)r); break; }
        case 6: { u32 a = ((u32)cpu.r[DX] << 16) | cpu.r[AX]; if (!v || a / v > 0xffff) interrupt(0); cpu.r[AX] = (u16)(a / v); cpu.r[DX] = (u16)(a % v); break; }
        case 7: { s32 a = (s32)(((u32)cpu.r[DX] << 16) | cpu.r[AX]); s16 b = (s16)v; if (!b) interrupt(0); long long q = (long long)a / b; s32 rr = a % b; if (q > 32767 || q < -32768) interrupt(0); cpu.r[AX] = (u16)q; cpu.r[DX] = (u16)rr; break; }
        } break; }
    case 0xf8: cpu.flags &= ~F_CF; break;
    case 0xf9: cpu.flags |= F_CF; break;
    case 0xfa: cpu.flags &= ~F_IF; break;
    case 0xfb: cpu.flags |= F_IF; break;
    case 0xfc: cpu.flags &= ~F_DF; break;
    case 0xfd: cpu.flags |= F_DF; break;
    case 0xfe: { decode_modrm(); int cf = cpu.flags & F_CF;
        if (reg_ == 0) wrm8((u8)incdec(rm8(), 0, 0)); else if (reg_ == 1) wrm8((u8)incdec(rm8(), 1, 0));
        else { fprintf(stderr, "bad fe\n"); exit(5); }
        setf(F_CF, cf); break; }
    case 0xff: { decode_modrm();
        switch (reg_) {
        case 0: case 1: { int cf = cpu.flags & F_CF; wrm16(incdec(rm16(), reg_, 1)); setf(F_CF, cf); break; }
        case 2: { u16 t = rm16(); push16(cpu.ip); cpu.ip = t; break; }
        case 3: { u16 o = rw(ea), s = rw(ea + 2); farcall(s, o); break; }
        case 4: cpu.ip = rm16(); break;
        case 5: { u16 o = rw(ea), s = rw(ea + 2); cpu.ip = o; setseg(CS, s); break; }
        case 6: push16(rm16()); break;
        default: fprintf(stderr, "bad ff\n"); exit(5);
        } break; }
    default:
        fprintf(stderr, "unimplemented opcode %02x at %04x:%04x\n", op, cpu.s[CS], cpu.ip - 1); exit(5);
    }
}

void cpu_run(u16 stop_cs, u16 stop_ip, int chk, u16 stop_sp) {
    cpu_stop = 0;
    while (!cpu_stop) {
        if (cpu.s[CS] == stop_cs && cpu.ip == stop_ip && (!chk || cpu.r[SP] == stop_sp)) return;
        cpu_step();
    }
}
