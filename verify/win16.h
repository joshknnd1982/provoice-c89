#ifndef WIN16_H
#define WIN16_H
#include <stdio.h>
#include "cpu.h"
typedef struct {
    char name[64]; u8 *file; long flen; u32 ne; int flags, autodata, heap, stack, ip, cs, sp, ss, nseg;
    u16 seg_sel[32]; u32 seg_base[32]; u32 seg_len[32]; int seg_flags[32]; u32 seg_off[32]; u32 seg_min[32];
    int ent_seg[512]; u16 ent_off[512]; int ent_flags[512]; int nent;
    char impmods[16][16]; int nimpmods; u32 impnames;
    u16 ds, hinst, hmod; int usage; int inited;
} Module;
typedef struct { u16 hwnd, msg, wp; u32 lp; u32 time; } Msg;
#define QMAX 256
typedef struct { int alive, native, mod; u16 ds; CPU ctx; u16 sp0; Msg q[QMAX]; int qh, nq; int waiting_msg; } Task;
extern Module mods[16]; extern int nmods; extern char moddir[512];
extern Task tasks[8]; extern int ntasks; extern int curtask;
extern FILE *wavout; extern u32 wav_total; extern int wav_bits, wav_rate, wav_ch; extern int verbose; extern u32 vtime;
extern void (*native_wndproc)(u16 hwnd, u16 msg, u16 wp, u32 lp);
void win16_init(void);
int load_module(const char *fname);
void init_dll(int mi);
int create_task(int mi);
int new_native_task(void);
u16 create_native_window(int task);
u32 export_addr(int mi, const char *name);
u32 call16(u16 cs, u16 ip, int nargs, const u16 *args);
void run_task_slice(int i);
int task_runnable(int i);
int fire_next_timer(void);
void post_msg(int task, u16 hwnd, u16 msg, u16 wp, u32 lp);
#endif
