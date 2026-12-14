#ifndef CPU_H
#define CPU_H
#include <stdint.h>
typedef uint8_t u8; typedef uint16_t u16; typedef uint32_t u32; typedef int16_t s16; typedef int32_t s32;

enum { AX, CX, DX, BX, SP, BP, SI, DI };
enum { ES, CS, SS, DS };
#define F_CF 0x0001
#define F_PF 0x0004
#define F_AF 0x0010
#define F_ZF 0x0040
#define F_SF 0x0080
#define F_TF 0x0100
#define F_IF 0x0200
#define F_DF 0x0400
#define F_OF 0x0800

typedef struct {
    u16 r[8];
    u16 s[4];
    u32 base[4];
    u16 ip;
    u16 flags;
} CPU;

#define MEMSIZE (64u<<20)
extern u8 *mem;
extern CPU cpu;
#define MAXSEL 8192
typedef struct { u32 base; u32 limit; int used; int code; } Desc;
extern Desc ldt[MAXSEL];
u32 selbase(u16 sel);
void setseg(int s, u16 sel);
u16 alloc_sel(u32 base, u32 limit, int code);
u16 alloc_sel_range(int n);
/* stop executing when CS:IP hits this */
extern u16 THUNK_SEL;
void cpu_run(u16 stop_cs, u16 stop_ip, int stop_sp_check, u16 stop_sp);
void cpu_step(void);
extern int (*thunk_handler)(u16 ip); /* called when CS==THUNK_SEL; returns 1 if should stop run */
extern volatile int cpu_stop;
extern unsigned long long icount;
void push16(u16 v); u16 pop16(void);
void gp_fault(u32 a);
#define NULLSEG_BASE 0x3ff0000u
static inline u8 rb(u32 a){a&=(MEMSIZE-1); if (a>=NULLSEG_BASE) gp_fault(a); return mem[a];}
static inline u16 rw(u32 a){a&=(MEMSIZE-1); if (a>=NULLSEG_BASE) gp_fault(a); return (u16)(mem[a]|(mem[(a+1)&(MEMSIZE-1)]<<8));}
extern u32 watch_addr; void watch_hit(u32 a, u8 v);
static inline void wb(u32 a,u8 v){a&=(MEMSIZE-1); if (a>=NULLSEG_BASE) gp_fault(a); if (a==watch_addr) watch_hit(a,v); mem[a]=v;}
static inline void ww(u32 a,u16 v){a&=(MEMSIZE-1); if (a>=NULLSEG_BASE) gp_fault(a); if (a==watch_addr||a+1==watch_addr) watch_hit(watch_addr, a==watch_addr?(u8)v:(u8)(v>>8)); mem[a]=(u8)v;mem[(a+1)&(MEMSIZE-1)]=(u8)(v>>8);}
static inline u32 lin(u16 sel,u16 off){return selbase(sel)+off;}
extern int trace;
#endif
