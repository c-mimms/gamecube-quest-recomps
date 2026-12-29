/* Graphics command stream: parses what the game sends to the GPU. */
#include "render.h"
#include "vr.h"

static u8 buf[(1 << 22) + 4];
static u32 len, need;      /* bytes waiting, and how many the command at the front takes */
u32 g_cp[256], g_bp[256], g_xf[0x1100], g_konst[8];
u32 g_tlut_version;
u8 g_tmem_tlut[0x80000];
static u32 bp_mask = 0xffffff;
static u64 draws, vertices, commands;

static u32 b16(const u8 *p) { return (u32)p[0] << 8 | p[1]; }
static u32 b32(const u8 *p) { return (u32)p[0] << 24 | (u32)p[1] << 16 | (u32)p[2] << 8 | p[3]; }

static u32 comp_size(u32 f) { static const u8 t[8] = { 1, 1, 2, 2, 4, 4, 4, 4 }; return t[f]; }
static u32 color_size(u32 f) { static const u8 t[8] = { 2, 3, 4, 2, 3, 4, 4, 4 }; return t[f]; }

u32 gx_vertex_size(u32 vat) {
    u32 lo = g_cp[0x50], hi = g_cp[0x60], a = g_cp[0x70 + vat], b = g_cp[0x80 + vat], c = g_cp[0x90 + vat], n = 0;
    for (int i = 0; i < 9; i++) n += lo >> i & 1;
    u32 t = lo >> 9 & 3;
    n += t == 1 ? ((a & 1) ? 3 : 2) * comp_size(a >> 1 & 7) : t ? t - 1 : 0;
    t = lo >> 11 & 3;
    if (t == 1) n += ((a >> 9 & 1) ? 9 : 3) * comp_size(a >> 10 & 7);
    else if (t) n += (t - 1) * ((a >> 9 & 1) && (a >> 31) ? 3 : 1);
    t = lo >> 13 & 3; n += t == 1 ? color_size(a >> 14 & 7) : t ? t - 1 : 0;
    t = lo >> 15 & 3; n += t == 1 ? color_size(a >> 18 & 7) : t ? t - 1 : 0;
    u32 cnt[8] = { a >> 21 & 1, b & 1, b >> 9 & 1, b >> 18 & 1, b >> 27 & 1, c >> 5 & 1, c >> 14 & 1, c >> 23 & 1 };
    u32 fmt[8] = { a >> 22 & 7, b >> 1 & 7, b >> 10 & 7, b >> 19 & 7, b >> 28 & 7, c >> 6 & 7, c >> 15 & 7, c >> 24 & 7 };
    for (int i = 0; i < 8; i++) { t = hi >> (2 * i) & 3; n += t == 1 ? (cnt[i] + 1) * comp_size(fmt[i]) : t ? t - 1 : 0; }
    return n;
}

static void bp_write(u32 v) {
    u32 r = v >> 24, d = v & 0xffffff;
    if (r == 0xfe) { bp_mask = d; return; }
    if (r >= 0xe0 && r < 0xe8 && (d & 0x800000)) {
        if (g_konst[r & 7] != d) { render_flush(); g_konst[r & 7] = d; }
        bp_mask = 0xffffff; return;
    }
    u32 merged = (g_bp[r] & ~bp_mask) | (d & bp_mask);
    if (merged != g_bp[r] || r == 0x65) render_flush();
    g_bp[r] = merged;
    bp_mask = 0xffffff;
    if (r == 0x45 && (d & 2)) gx_pe(1, 0);
    else if (r == 0x47) gx_pe(0, d & 0xffff);
    else if (r == 0x52) render_copy(d);
    else if (r == 0x65) {
        u32 at = (d & 0x3ff) << 9, n = (d >> 10 & 0x7ff) * 32;
        if (at + n > sizeof g_tmem_tlut) n = sizeof g_tmem_tlut - at;
        memcpy(g_tmem_tlut + at, g_mem + 0x80000000u + ((g_bp[0x64] & 0x1fffff) << 5), n);
        g_tlut_version++;
    }
}

/* Viewport and projection are read when a batch is drawn; the rest is applied per vertex. */
static void xf_write(u32 a, u32 v) {
    if (a >= 0x1100 || g_xf[a] == v) return;
    if (a >= 0x101a && a < 0x1027) render_flush();
    g_xf[a] = v; g_xf_version++;
}

static u32 run(const u8 *p, u32 n);

static u32 more(u32 bytes) { need = bytes; return 0; }

static u32 one(const u8 *p, u32 n) {
    u32 op = p[0];
    if (op == 0x00 || op == 0x48 || op == 0x44) return 1;
    if (op == 0x08) { if (n < 6) return more(6); u32 v = b32(p + 2); if (g_cp[p[1]] != v) { g_cp[p[1]] = v; g_cp_version++; } return 6; }
    if (op == 0x10) {
        if (n < 5) return more(5);
        u32 c = b16(p + 1) + 1, a = b16(p + 3);
        if (n < 5 + 4 * c) return more(5 + 4 * c);
        for (u32 i = 0; i < c; i++) xf_write(a + i, b32(p + 5 + 4 * i));
        return 5 + 4 * c;
    }
    if (op >= 0x20 && op < 0x40 && !(op & 7)) {
        if (n < 5) return more(5);
        u32 arr = 12 + (op >> 3 & 3), idx = b16(p + 1), c = (u32)(p[3] >> 4) + 1, a = b16(p + 3) & 0xfff;
        u32 src = 0x80000000u | ((g_cp[0xa0 + arr] + g_cp[0xb0 + arr] * idx) & 0x3ffffff);
        for (u32 i = 0; i < c; i++) xf_write(a + i, rd32(src + 4 * i));
        return 5;
    }
    if (op == 0x40) {
        if (n < 9) return more(9);
        u32 a = 0x80000000u | (b32(p + 1) & 0x3ffffff), s = b32(p + 5);
        if (run(g_mem + a, s) != s) fprintf(stderr, "[display list %08x size %x stopped early]\n", a, s);
        return 9;
    }
    if (op == 0x61) { if (n < 5) return more(5); bp_write(b32(p + 1)); return 5; }
    if (op >= 0x80 && op < 0xc0) {
        if (n < 3) return more(3);
        u32 c = b16(p + 1), s = gx_vertex_size(op & 7);
        if (n < 3 + c * s) return more(3 + c * s);
        draws++; vertices += c;
        if (c) render_draw(op, p + 3, c, s);
        return 3 + c * s;
    }
    fprintf(stderr, "[unknown GPU command %02x]\n", op);
    backtrace_guest(g_cpu);
    exit(5);
}

static u32 run(const u8 *p, u32 n) {
    u32 i = 0;
    while (i < n) { u32 k = one(p + i, n - i); if (!k) break; commands++; i += k; }
    return i;
}

void gx_write(u32 v, int size) {
    v = __builtin_bswap32(v << (32 - 8 * size));
    memcpy(buf + len, &v, 4);
    len += (u32)size;
    if (len < need) return;
    need = 0;
    u32 used = run(buf, len);
    if (used) { memmove(buf, buf + used, len - used); len -= used; }
}

void gx_frame(u32 frame, u32 xfb) {
    render_present(frame);
    debug_field(frame);
    extern void watch_print(void); watch_print();
    static u64 d0;
    static u32 stop;
    if (!stop) stop = getenv("NF_FRAMES") ? (u32)atoi(getenv("NF_FRAMES")) : 600;
    if (frame % 60 == 0 || draws != d0) if (frame % 30 == 0)
        printf("[field %u: %llu draws, %llu batches, %llu vertices, %llu commands so far, thread %08x lr %08x]\n", frame, (unsigned long long)draws, (unsigned long long)g_batches, (unsigned long long)vertices, (unsigned long long)commands, rd32(0x800000e4), g_cpu->lr);
    d0 = draws;
    if (frame >= stop) {
        if (getenv("SMB_TEST_STATS")) {
            extern int smb_game_mode(void);
            extern int smb_in_game(void);
            extern int smb_ball_pos(float out[3]);
            extern DollhouseAnchor g_dollhouse;
            extern u32 g_haptic_events;
            float bp[3] = { 0, 0, 0 };
            int have_bp = smb_ball_pos(bp);
            printf("[smb-stats] mode=%d in_game=%d have_bp=%d ball=(%.3f,%.3f,%.3f) tilt=(%.3f,%.3f) haptics=%u sfx_peak=%u dtk_peak=%u audio_blocks=%llu ptr=(%d,%.1f,%.1f) focus=(%.1f,%.1f)\n",
                   smb_game_mode(), smb_in_game(), have_bp, bp[0], bp[1], bp[2],
                   g_dollhouse.tilt_x, g_dollhouse.tilt_y, g_haptic_events,
                   g_sfx_peak, g_dtk_peak, (unsigned long long)g_audio_blocks,
                   g_pointer.active, g_pointer.gc_dx, g_pointer.gc_dz,
                   g_pointer.world_focus[0], g_pointer.world_focus[2]);
        }
        extern void hw_dump(void); hw_dump(); printf("[stopping after %u fields]\n", frame); backtrace_guest(g_cpu); exit(0);
    }
}
