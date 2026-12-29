#pragma once
#include <stdint.h>
#include <string.h>
#include <math.h>
typedef uint8_t u8; typedef uint16_t u16; typedef uint32_t u32; typedef uint64_t u64;
typedef int8_t s8; typedef int16_t s16; typedef int32_t s32; typedef int64_t s64;

typedef struct Cpu {
    u32 r[32];
    double f[32];
    double p[32];
    u8 cr[8];
    u32 lr, ctr, ca, ov, so;
    u32 fpscr, msr, srr0, srr1, dec;
    u32 gqr[8], hid0, hid2, wpar, l2cr, sprg[4], dmau, dmal;
    u32 spr_misc[1024];
    volatile u32 irq;
    u32 irq_cnt;
} Cpu;

typedef void (*GuestFn)(Cpu *);
/* Guest address 0 sits at a fixed host address, so that generated code need not load it. */
#ifdef __ANDROID__
#define g_mem ((u8 *)0x1000000000ull)
#else
#define g_mem ((u8 *)0x10000000000ull)
#endif
extern GuestFn g_table[];
#define TEXT_BASE 0x80007100u

#define LIKELY(x) __builtin_expect(!!(x), 1)
#define UNLIKELY(x) __builtin_expect(!!(x), 0)
#define TAIL __attribute__((musttail)) return
#define IS_IO(a) (((a) & 0xff000000u) == 0xcc000000u)

u32 io_read(u32 a, int size);
void io_write(u32 a, u32 v, int size);
void io_write64(u32 a, u64 v);
void poll_irq(Cpu *c);
extern int g_di_busy;
static inline void tick_irq(Cpu *c) { if (UNLIKELY(++c->irq_cnt >= (g_di_busy ? 64u : 512u))) { c->irq_cnt = 0; poll_irq(c); } }
void guest_trap(Cpu *c, u32 pc, const char *why);
void guest_syscall(Cpu *c, u32 pc);
void guest_rfi(Cpu *c, u32 pc);
u64 guest_timebase(void);
void guest_call(Cpu *c, u32 addr);
void cache_zero(u32 a);
void locked_cache_dma(Cpu *c);

static inline u32 rd8(u32 a)  { if (UNLIKELY(IS_IO(a))) return io_read(a, 1); return g_mem[a]; }
static inline u32 rd16(u32 a) { if (UNLIKELY(IS_IO(a))) return io_read(a, 2); u16 v; memcpy(&v, g_mem + a, 2); return __builtin_bswap16(v); }
static inline u32 rd32(u32 a) { if (UNLIKELY(IS_IO(a))) return io_read(a, 4); u32 v; memcpy(&v, g_mem + a, 4); return __builtin_bswap32(v); }
static inline u64 rd64(u32 a) { u64 v; memcpy(&v, g_mem + a, 8); return __builtin_bswap64(v); }
#ifdef WATCH_WRITES
extern u32 g_watch_write;
void watch_hit(u32 a, u32 v);
#define WATCH(a, v) if (UNLIKELY(((a) & 0x3fffffffu) == (g_watch_write & 0x3fffffffu) && g_watch_write)) watch_hit(a, v)
#else
#define WATCH(a, v)
#endif
static inline void wr8(u32 a, u32 v)  { WATCH(a, v); if (UNLIKELY(IS_IO(a))) { io_write(a, v & 0xff, 1); return; } g_mem[a] = (u8)v; }
static inline void wr16(u32 a, u32 v) { WATCH(a, v); if (UNLIKELY(IS_IO(a))) { io_write(a, v & 0xffff, 2); return; } u16 t = __builtin_bswap16((u16)v); memcpy(g_mem + a, &t, 2); }
static inline void wr32(u32 a, u32 v) { WATCH(a, v); if (UNLIKELY(IS_IO(a))) { io_write(a, v, 4); return; } u32 t = __builtin_bswap32(v); memcpy(g_mem + a, &t, 4); }
static inline void wr64(u32 a, u64 v) { if (UNLIKELY(IS_IO(a))) { io_write64(a, v); return; } u64 t = __builtin_bswap64(v); memcpy(g_mem + a, &t, 8); }

static inline float  b2f(u32 v) { float f; memcpy(&f, &v, 4); return f; }
static inline u32    f2b(float f) { u32 v; memcpy(&v, &f, 4); return v; }
static inline double b2d(u64 v) { double f; memcpy(&f, &v, 8); return f; }
static inline u64    d2b(double f) { u64 v; memcpy(&v, &f, 8); return v; }

static inline u32 rotl(u32 v, u32 n) { n &= 31; return n ? v << n | v >> (32 - n) : v; }
static inline void cmp_s(Cpu *c, int f, s32 a, s32 b) { c->cr[f] = (u8)((a < b ? 8 : a > b ? 4 : 2) | (c->so & 1)); }
static inline void cmp_u(Cpu *c, int f, u32 a, u32 b) { c->cr[f] = (u8)((a < b ? 8 : a > b ? 4 : 2) | (c->so & 1)); }
static inline void cmp_f(Cpu *c, int f, double a, double b) { c->cr[f] = a < b ? 8 : a > b ? 4 : a == b ? 2 : 1; }
static inline u32 crbit(const Cpu *c, int b) { return c->cr[b >> 2] >> (3 - (b & 3)) & 1; }
static inline void set_crbit(Cpu *c, int b, u32 v) { u32 m = 8u >> (b & 3); c->cr[b >> 2] = (u8)((c->cr[b >> 2] & ~m) | (v ? m : 0)); }
static inline u32 get_cr(const Cpu *c) { u32 v = 0; for (int i = 0; i < 8; i++) v = v << 4 | c->cr[i]; return v; }
static inline void set_cr(Cpu *c, u32 v, u32 m) { for (int i = 0; i < 8; i++) if (m >> (7 - i) & 1) c->cr[i] = v >> (28 - 4 * i) & 15; }
static inline u32 get_xer(const Cpu *c) { return c->so << 31 | c->ov << 30 | c->ca << 29 | (c->spr_misc[1] & 0x7f); }
static inline void set_xer(Cpu *c, u32 v) { c->so = v >> 31; c->ov = v >> 30 & 1; c->ca = v >> 29 & 1; c->spr_misc[1] = v & 0x7f; }

static inline u32 add_c(Cpu *c, u32 a, u32 b, u32 k) { u64 t = (u64)a + b + k; c->ca = (u32)(t >> 32); return (u32)t; }
static inline u32 sraw(Cpu *c, u32 v, u32 n) {
    n &= 63; s32 s = (s32)v;
    if (n > 31) { c->ca = s < 0; return (u32)(s >> 31); }
    c->ca = s < 0 && n && (v << (32 - n)) != 0;
    return (u32)(s >> n);
}
static inline u32 divw(u32 a, u32 b) { if (!b || (a == 0x80000000u && b == 0xffffffffu)) return (s32)a < 0 ? 0xffffffffu : 0; return (u32)((s32)a / (s32)b); }
static inline u32 divwu(u32 a, u32 b) { return b ? a / b : 0; }
static inline u32 clz(u32 v) { return v ? (u32)__builtin_clz(v) : 32; }

static inline u64 fctiw(double d, int mode) {
    s32 r;
    if (d != d) r = (s32)0x80000000;
    else {
        if (mode == 1) d = trunc(d); else if (mode == 2) d = ceil(d); else if (mode == 3) d = floor(d); else d = rint(d);
        r = d >= 2147483647.0 ? 0x7fffffff : d <= -2147483648.0 ? (s32)0x80000000 : (s32)d;
    }
    return 0xfff8000000000000ull | (u32)r;
}
static inline double fsel(double a, double b, double c) { return a >= 0.0 ? b : c; }
static inline double c25(double d) { return (double)(float)d; }
static inline void set_fprf(Cpu *c, double v) {
    u64 b = d2b(v);
    u32 sign = (u32)(b >> 63), exp = (u32)((b >> 52) & 0x7ff), frac = (u32)(b & 0xfffffffffffffull ? 1 : 0);
    u32 fprf;
    if (exp == 0x7ff) fprf = frac ? 0x11 : (sign ? 0x09 : 0x05);
    else if (exp == 0) fprf = frac ? (sign ? 0x18 : 0x14) : (sign ? 0x12 : 0x02);
    else fprf = sign ? 0x08 : 0x04;
    c->fpscr = (c->fpscr & ~0x1f000u) | (fprf << 12);
}

static inline double power2(int n) { return b2d((u64)(1023 + n) << 52); }
static inline double dequant(u32 a, u32 type, u32 scale, u32 *step) {
    int s = (int)(scale & 63); if (s > 31) s -= 64;
    double k = power2(-s);
    switch (type) {
    case 4: *step = 1; return (double)rd8(a) * k;
    case 5: *step = 2; return (double)rd16(a) * k;
    case 6: *step = 1; return (double)(s8)rd8(a) * k;
    case 7: *step = 2; return (double)(s16)rd16(a) * k;
    default: *step = 4; return (double)b2f(rd32(a));
    }
}
static inline u32 quant(u32 a, double v, u32 type, u32 scale) {
    int s = (int)(scale & 63); if (s > 31) s -= 64;
    double q = v * power2(s);
    if (q != q) q = 0;
#define CL(lo, hi) (q < lo ? lo : q > hi ? hi : q)
    switch (type) {
    case 4: wr8(a, (u32)CL(0, 255)); return 1;
    case 5: wr16(a, (u32)CL(0, 65535)); return 2;
    case 6: wr8(a, (u32)(s32)CL(-128, 127)); return 1;
    case 7: wr16(a, (u32)(s32)CL(-32768, 32767)); return 2;
    default: wr32(a, f2b((float)v)); return 4;
    }
#undef CL
}
static inline void psq_l(Cpu *c, int d, u32 a, int w, int i) {
    u32 g = c->gqr[i], st;
    if (LIKELY(!(g >> 16 & 7) && !IS_IO(a))) {
        c->f[d] = (double)b2f(rd32(a));
        c->p[d] = w ? 1.0 : (double)b2f(rd32(a + 4));
        return;
    }
    c->f[d] = dequant(a, g >> 16 & 7, g >> 24, &st);
    c->p[d] = w ? 1.0 : dequant(a + st, g >> 16 & 7, g >> 24, &st);
}
static inline void psq_st(Cpu *c, int s, u32 a, int w, int i) {
    u32 g = c->gqr[i];
    if (LIKELY(!(g & 7))) {
        wr32(a, f2b((float)c->f[s]));
        if (!w) wr32(a + 4, f2b((float)c->p[s]));
        return;
    }
    u32 st = quant(a, c->f[s], g & 7, g >> 8);
    if (!w) quant(a + st, c->p[s], g & 7, g >> 8);
}
