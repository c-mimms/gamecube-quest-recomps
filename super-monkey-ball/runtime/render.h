#pragma once
#include "host.h"
extern u32 g_cp[256], g_bp[256], g_xf[0x1100], g_konst[8];
extern u32 g_xf_version, g_cp_version, g_tlut_version;  /* change when a matrix, light, vertex format or TLUT does */
extern u8 g_tmem_tlut[0x80000];
void render_init(void);
void render_draw(u32 op, const u8 *data, u32 count, u32 vsize);
void render_copy(u32 v);
void render_present(u32 frame);
void render_flush(void);
void platform_init(void);
void platform_restart(void);         /* start the program again; the handoff file is written */
int game_run(const char *dir);       /* DIR holds the disc's sys and files folders */
void platform_field(u32 frame);     /* once per field: show, save, wait */
extern u64 g_batches;
extern int g_mtx_log;
void debug_field(u32 frame);
void debug_draw(u32 pm, u32 count);
