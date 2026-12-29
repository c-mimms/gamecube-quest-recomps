#pragma once
#include "cpu.h"
#include <stdio.h>
#include <stdlib.h>

extern Cpu *g_cpu;
extern u64 g_time;
extern int g_verbose;
extern int g_driving;
void os_select_elf(int driving);
#define TICKS_PER_SEC 40500000ull

enum { INT_DI = 2, INT_SI = 3, INT_EXI = 4, INT_AI = 5, INT_DSP = 6, INT_VI = 8, INT_PE_TOKEN = 9, INT_PE_FINISH = 10, INT_CP = 11 };
void pi_set(int bit, int on);
int pi_pending(void);
void hw_init(void);
void hw_tick(void);
u64 hw_next_event(void);

void disc_open(const char *dir);
void disc_read(u32 offset, u32 len, u8 *dst);
u32 disc_file(const char *name, u32 *len);

void gx_write(u32 v, int size);
void gx_pe(int finish, u32 token);
u16 gx_cp_read(u32 a);
void gx_frame(u32 frame, u32 xfb);

typedef struct { u16 buttons; u8 sx, sy, cx, cy, l, r; } Pad;
void pad_read(Pad *p, u32 frame);

/* dsp.c */
extern u64 g_audio_blocks;
extern u32 g_audio_peak;
void dsp_run_ax(u32 cl_addr, const u8 *aram);
void dsp_run_jaudio(u32 pb_addr, u32 nvoices, u32 coef_addr, u32 subframes, u32 master_vol, u32 dst_l, u32 dst_r, const u8 *aram);
void audio_dma(const u8 *src_be, u32 bytes);
u32 audio_pull(s16 *out_stereo, u32 frames);
void audio_close(void);

void backtrace_guest(Cpu *c);
