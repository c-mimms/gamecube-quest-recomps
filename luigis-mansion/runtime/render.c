/* GameCube GPU, recording side: decodes what the game draws into a List (list.h). Vertices keep the game's own
   coordinates; matrices and lights go into a table the vertex shader reads, so draws with different matrices still merge. */
#include <arm_neon.h>
#include "render.h"
#include "list.h"
#include <math.h>

static List *L;
static u32 draw_from;           /* NF_DRAW_FROM=FIELD skips drawing before that field, to reach a test point sooner */
static u32 field_no = 1, list_no = 1;
static int stereo, cur_eye;
static u32 scenery;            /* the field in which 3D scenery was last drawn */
Source g_source[MAXPROG];
u32 g_xf_version = 1, g_cp_version = 1;
u64 g_batches;
u32 layout_stride(u32 l);

static float fu(u32 v) { float f; memcpy(&f, &v, 4); return f; }
static float xff(u32 a) { return fu(g_xf[a]); }
static float clampf(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }
static u32 be32(const u8 *p) { u32 v; memcpy(&v, p, 4); return __builtin_bswap32(v); }
static s32 be16(const u8 *p) { return (s16)(p[0] << 8 | p[1]); }

/* ---- vertex decoding, one attribute at a time ---- */
typedef struct { u32 mode, off, fmt, n; float k; const u8 *base; u32 stride, step; } Column;
static Column c_pos, c_nrm[3], c_col[2], c_tc[8];
static u32 idx_bytes, vcd_layout, n_tc;
static u32 mtx_at[9];           /* offset + 1 of each per-vertex matrix index, position first */

static u32 comp_bytes(u32 f) { return f < 2 ? 1 : f < 4 ? 2 : 4; }

static u32 column(Column *c, u32 mode, u32 off, u32 arr, u32 fmt, u32 n, u32 frac, u32 size) {
    *c = (Column){ .mode = mode, .off = off, .fmt = fmt, .n = n, .k = 1.0f / (float)(1u << frac) };
    if (mode > 1) { c->base = g_mem + 0x80000000u + (g_cp[0xa0 + arr] & 0x1ffffff); c->stride = g_cp[0xb0 + arr] & 0xff; }
    return mode == 0 ? 0 : mode == 1 ? size : mode - 1;
}

static void read_formats(u32 vat) {
    u32 lo = g_cp[0x50], hi = g_cp[0x60], a = g_cp[0x70 + vat], b = g_cp[0x80 + vat], c = g_cp[0x90 + vat], at = 0;
    vcd_layout = 0;
    for (u32 i = 0; i < 9; i++) { mtx_at[i] = lo >> i & 1 ? ++at : 0; if (mtx_at[i]) vcd_layout |= i ? AT_TM : AT_PM; }
    int dq = a >> 30 & 1;
    u32 f = a >> 1 & 7, n = (a & 1) ? 3 : 2, frac = f > 3 || (f < 2 && !dq) ? 0 : a >> 4 & 31;
    at += column(&c_pos, lo >> 9 & 3, at, 0, f, n, frac, n * comp_bytes(f));
    u32 m = lo >> 11 & 3, nbt = a >> 9 & 1;
    f = a >> 10 & 7; frac = f == 1 ? 6 : f == 3 ? 14 : 0;
    for (u32 i = 0; i < 3; i++) c_nrm[i].mode = 0;
    if (m) {
        u32 bytes = 3 * comp_bytes(f), three = nbt && (a >> 31) && m > 1;
        vcd_layout |= AT_NRM | (nbt ? AT_NBT : 0);
        for (u32 i = 0; i < (nbt ? 3 : 1); i++) {
            u32 used = column(&c_nrm[i], m, at, 1, f, 3, frac, bytes);
            if (m > 1) c_nrm[i].base += i * bytes;
            if (m == 1 || three || i == 0) at += used;
            else c_nrm[i].off = c_nrm[0].off;
        }
    }
    static const u32 color_bytes[8] = { 2, 3, 4, 2, 3, 4, 4, 4 };
    for (u32 i = 0; i < 2; i++) {
        m = lo >> (13 + 2 * i) & 3; f = i ? a >> 18 & 7 : a >> 14 & 7;
        at += column(&c_col[i], m, at, 2 + i, f, 4, 0, color_bytes[f]);
        if (m) vcd_layout |= i ? AT_C1 : AT_C0;
    }
    u32 el[8] = { a >> 21, b, b >> 9, b >> 18, b >> 27, c >> 5, c >> 14, c >> 23 };
    u32 fm[8] = { a >> 22, b >> 1, b >> 10, b >> 19, b >> 28, c >> 6, c >> 15, c >> 24 };
    u32 fr[8] = { a >> 25, b >> 4, b >> 13, b >> 22, c, c >> 9, c >> 18, c >> 27 };
    n_tc = 0;
    for (u32 i = 0; i < 8; i++) {
        m = hi >> (2 * i) & 3; f = fm[i] & 7; n = (el[i] & 1) + 1;
        frac = f > 3 || (f < 2 && !dq) ? 0 : fr[i] & 31;
        at += column(&c_tc[i], m, at, 4 + i, f, n, frac, n * comp_bytes(f));
        if (m) n_tc = i + 1;
    }
    vcd_layout |= (n_tc + 1) / 2 << AT_TC_SHIFT;
    idx_bytes = at;
}

#define EACH(BODY) for (u32 i = 0; i < count; i++, data += vsize, out += os) { \
    const u8 *s = c->mode == 1 ? data : c->base + c->stride * (c->mode == 2 ? data[0] : (u32)data[0] << 8 | data[1]); float *o = (float *)out; BODY }

/* Big-endian numbers to floats. Reads up to 16 bytes at S. */
static inline float32x4_t shorts(const u8 *s, float k) { return vmulq_n_f32(vcvtq_f32_s32(vmovl_s16(vreinterpret_s16_u8(vrev16_u8(vld1_u8(s))))), k); }
static inline float32x4_t words(const u8 *s) { return vreinterpretq_f32_u8(vrev32q_u8(vld1q_u8(s))); }
static inline void put3(float *o, float32x4_t v) { vst1_f32(o, vget_low_f32(v)); vst1q_lane_f32(o + 2, v, 2); }

static void floats(const Column *c, const u8 *data, u32 vsize, u32 count, u8 *out, u32 os) {
    float k = c->k;
    u32 n = c->n;
    data += c->off;
    switch (c->fmt) {
    case 0: EACH(for (u32 j = 0; j < n; j++) o[j] = (float)s[j] * k;) break;
    case 1: EACH(for (u32 j = 0; j < n; j++) o[j] = (float)(s8)s[j] * k;) break;
    case 2: EACH(for (u32 j = 0; j < n; j++) o[j] = (float)(u16)be16(s + 2 * j) * k;) break;
    case 3:
        if (n == 3) EACH(put3(o, shorts(s, k));)
        else if (n == 2) EACH(vst1_f32(o, vget_low_f32(shorts(s, k)));)
        else EACH(o[0] = (float)be16(s) * k;)
        break;
    default:
        if (n == 3) EACH(put3(o, words(s));)
        else if (n == 2) EACH(vst1_f32(o, vget_low_f32(words(s)));)
        else EACH(u32 v = be32(s); memcpy(o, &v, 4);)
        break;
    }
}

static void colors(const Column *c, const u8 *data, u32 vsize, u32 count, u8 *out, u32 os) {
    u32 v;
    data += c->off;
    switch (c->fmt) {
    case 0: EACH((void)o; v = (u32)s[0] << 8 | s[1]; out[0] = (u8)((v >> 11) * 255 / 31); out[1] = (u8)((v >> 5 & 63) * 255 / 63); out[2] = (u8)((v & 31) * 255 / 31); out[3] = 255;) break;
    case 1: case 2: EACH((void)o; memcpy(out, s, 3); out[3] = 255;) break;
    case 3: EACH((void)o; out[0] = (u8)((s[0] >> 4) * 17); out[1] = (u8)((s[0] & 15) * 17); out[2] = (u8)((s[1] >> 4) * 17); out[3] = (u8)((s[1] & 15) * 17);) break;
    case 4: EACH((void)o; v = (u32)s[0] << 16 | (u32)s[1] << 8 | s[2]; for (int j = 0; j < 4; j++) out[j] = (u8)((v >> (18 - 6 * j) & 63) * 255 / 63);) break;
    default: EACH((void)o; memcpy(out, s, 4);) break;
    }
}

/* ---- vertex shader state ---- */
typedef struct { u32 layout, ng, nchan, ctl[4], texgen[8], dual, postn; } VKey;
typedef struct { u32 gen, order[8], cenv[16], aenv[16], ksel[8], alpha, fog, ind[16], iref; } FKey;
typedef struct { VKey v; FKey f; } Key;
static VKey vkey;

static VKey vertex_key(void) {
    VKey k; memset(&k, 0, sizeof k);
    k.layout = vcd_layout;
    k.ng = g_xf[0x103f] & 15; if (k.ng > 8) k.ng = 8;
    k.nchan = g_xf[0x1009] & 3; if (k.nchan > 2) k.nchan = 2;
    for (u32 c = 0; c < k.nchan; c++) for (u32 a = 0; a < 2; a++) { u32 v = g_xf[0x100e + 2 * a + c]; k.ctl[2 * c + a] = v & 2 ? v & 0x7fff : v & 1; }
    k.dual = g_xf[0x1012] & 1;
    for (u32 t = 0; t < k.ng; t++) { k.texgen[t] = g_xf[0x1040 + t] & 0x3ffff; if (k.dual) k.postn |= (g_xf[0x1050 + t] >> 8 & 1) << t; }
    return k;
}
static int any_lit(const VKey *k) { return ((k->ctl[0] | k->ctl[1] | k->ctl[2] | k->ctl[3]) & 2) != 0; }
static int bump(const VKey *k) { for (u32 t = 0; t < k->ng; t++) if ((k->texgen[t] >> 4 & 7) == 1) return 1; return 0; }

/* The table the vertex shader reads. A block is: header, matrices, texture matrices, colours. Lights are kept apart. */
static float *rows(u32 n) { return (float *)blob_add(&L->consts, 16 * n); }
static u32 light_at, light_list;
static u32 light_copy[128];

static u32 lights(void) {
    if (light_list == list_no && !memcmp(light_copy, g_xf + 0x600, sizeof light_copy)) return light_at;
    memcpy(light_copy, g_xf + 0x600, sizeof light_copy);
    light_list = list_no;
    light_at = L->consts.n / 16;
    float *o = rows(40);
    for (u32 l = 0; l < 8; l++) {
        u32 b = 0x600 + 16 * l;
        for (u32 i = 0; i < 4; i++) *o++ = (float)(g_xf[b + 3] >> (24 - 8 * i) & 255) / 255;
        for (u32 v = 0; v < 4; v++) { for (u32 i = 0; i < 3; i++) *o++ = xff(b + 4 + 3 * v + i); *o++ = 0; }
    }
    return light_at;
}

static u32 block(const VKey *k) {
    u32 light = any_lit(k) || bump(k) ? lights() : 0;
    u32 at = L->consts.n / 16, pm = g_cp[0x30] & 63, n = 1 + (k->layout & (AT_PM | AT_TM) ? 96 : 6) + 2 * k->nchan;
    for (u32 t = 0; t < k->ng; t++) if (!(k->texgen[t] >> 4 & 7)) n += (k->layout & AT_TM ? 0 : 3) + (k->dual ? 3 : 0);
    float *o = rows(n);
    o[0] = (float)light; o[1] = (float)pm; o[2] = o[3] = 0; o += 4;
    if (k->layout & (AT_PM | AT_TM)) {
        memcpy(o, g_xf, 1024); o += 256;
        for (u32 r = 0; r < 32; r++, o += 4) { memcpy(o, g_xf + 0x400 + 3 * r, 12); o[3] = 0; }
    } else {
        memcpy(o, g_xf + 4 * pm, 48); o += 12;
        for (u32 r = 0; r < 3; r++, o += 4) { memcpy(o, g_xf + 0x400 + 3 * ((pm & 31) + r), 12); o[3] = 0; }
    }
    for (u32 t = 0; t < k->ng; t++) {
        if (k->texgen[t] >> 4 & 7) continue;
        u32 m = t < 4 ? g_cp[0x30] >> (6 + 6 * t) & 63 : g_cp[0x40] >> (6 * (t - 4)) & 63;
        if (!(k->layout & AT_TM)) { memcpy(o, g_xf + 4 * m, 48); o += 12; }
        for (u32 r = 0; r < 3 && k->dual; r++, o += 4) memcpy(o, g_xf + 0x500 + 4 * ((g_xf[0x1050 + t] + r) & 63), 16);
    }
    for (u32 c = 0; c < k->nchan; c++) for (u32 r = 0; r < 2; r++) for (u32 i = 0; i < 4; i++) *o++ = (float)(g_xf[0x100a + 2 * r + c] >> (24 - 8 * i) & 255) / 255;
    return at;
}

/* ---- textures ---- */
typedef struct { u32 addr, w, h, fmt, tlut, levels; u64 hash; u32 seen, used, tlut_ver; int efb, both; } Tex;
static Tex texs[MAXTEX];
static u32 ntex;
#define TEX_BUCKETS 2048
static u16 tex_head[TEX_BUCKETS], tex_next[MAXTEX];
static u32 tex_bucket(u32 addr) { return ((addr >> 5) * 2654435761u) >> 21; }

static Cmd *command(u32 op) { Cmd *c = (Cmd *)blob_add(&L->cmd, sizeof(Cmd)); memset(c, 0, sizeof *c); c->op = (u8)op; return c; }

static u64 mix(u64 h, u64 w) { h = (h ^ w) * 0xff51afd7ed558ccdull; return h ^ h >> 32; }
static u64 hash_bytes(const u8 *p, u32 n) {
    u64 h[4] = { 0x9e3779b97f4a7c15ull ^ n, 1, 2, 3 }, w[4];
    for (; n >= 32; n -= 32, p += 32) { memcpy(w, p, 32); for (int i = 0; i < 4; i++) h[i] = mix(h[i], w[i]); }
    for (; n >= 8; n -= 8, p += 8) { memcpy(w, p, 8); h[0] = mix(h[0], w[0]); }
    return mix(mix(mix(h[0], h[1]), h[2]), h[3]);
}
static const u8 blk_w[16] = { 8, 8, 8, 4, 4, 4, 4, 8, 8, 8, 4, 8, 8, 8, 8, 8 }, blk_h[16] = { 8, 4, 4, 4, 4, 4, 4, 4, 8, 4, 4, 4, 4, 4, 8, 8 };
static u32 level_bytes(u32 w, u32 h, u32 f) { return (w + blk_w[f] - 1) / blk_w[f] * ((h + blk_h[f] - 1) / blk_h[f]) * (f == 6 ? 64 : 32); }

static u32 rgba(u32 r, u32 g, u32 b, u32 a) { return r | g << 8 | b << 16 | a << 24; }
static u32 c565(u32 v) { u32 r = v >> 11, g = v >> 5 & 63, b = v & 31; return rgba(r << 3 | r >> 2, g << 2 | g >> 4, b << 3 | b >> 2, 255); }
static u32 c5a3(u32 v) {
    if (v & 0x8000) { u32 r = v >> 10 & 31, g = v >> 5 & 31, b = v & 31; return rgba(r << 3 | r >> 2, g << 3 | g >> 2, b << 3 | b >> 2, 255); }
    u32 a = v >> 12 & 7; return rgba((v >> 8 & 15) * 17, (v >> 4 & 15) * 17, (v & 15) * 17, a << 5 | a << 2 | a >> 1);
}
static u32 cia8(u32 v) { u32 i = v & 255; return rgba(i, i, i, v >> 8); }
static u32 pal(u32 tl, u32 i) {
    u32 at = ((tl & 0x3ff) << 9) + 2 * i;
    if (at + 1 >= sizeof g_tmem_tlut) return 0;
    u32 v = (u32)g_tmem_tlut[at] << 8 | g_tmem_tlut[at + 1], f = tl >> 10 & 3;
    return f == 0 ? cia8(v) : f == 1 ? c565(v) : c5a3(v);
}
static void decode_tex(const u8 *s, u32 w, u32 h, u32 f, u32 tl, u32 *out) {
    u32 bw = blk_w[f], bh = blk_h[f];
#define PUT(X, Y, V) do { u32 xx = bx + (X), yy = by + (Y); if (xx < w && yy < h) out[yy * w + xx] = (V); } while (0)
    for (u32 by = 0; by < h; by += bh) for (u32 bx = 0; bx < w; bx += bw) {
        if (f == 14) {
            for (u32 q = 0; q < 4; q++, s += 8) {
                u32 a = (u32)s[0] << 8 | s[1], b = (u32)s[2] << 8 | s[3], c[4] = { c565(a), c565(b) };
#define CH(v, k) ((v) >> (8 * (k)) & 255)
                u32 m[2][3];
                for (u32 k = 0; k < 3; k++) {
                    u32 p = CH(c[0], k), r = CH(c[1], k);
                    if (a > b) { m[0][k] = (5 * p + 3 * r) >> 3; m[1][k] = (3 * p + 5 * r) >> 3; } else m[0][k] = m[1][k] = (p + r) / 2;
                }
                c[2] = rgba(m[0][0], m[0][1], m[0][2], 255); c[3] = rgba(m[1][0], m[1][1], m[1][2], a > b ? 255 : 0);
                for (u32 y = 0; y < 4; y++) for (u32 x = 0; x < 4; x++) PUT((q & 1) * 4 + x, (q >> 1) * 4 + y, c[s[4 + y] >> (6 - 2 * x) & 3]);
            }
            continue;
        }
        if (f == 6) {
            for (u32 i = 0; i < 16; i++) PUT(i & 3, i >> 2, rgba(s[2 * i + 1], s[32 + 2 * i], s[33 + 2 * i], s[2 * i]));
            s += 64; continue;
        }
        for (u32 y = 0; y < bh; y++) for (u32 x = 0; x < bw; x++) {
            u32 i = y * bw + x, v;
            switch (f) {
            case 0: v = (s[i >> 1] >> (i & 1 ? 0 : 4) & 15) * 17; v = rgba(v, v, v, v); break;
            case 1: v = s[i]; v = rgba(v, v, v, v); break;
            case 2: v = (s[i] & 15) * 17; v = rgba(v, v, v, (s[i] >> 4) * 17u); break;
            case 3: v = cia8((u32)s[2 * i] << 8 | s[2 * i + 1]); break;
            case 4: v = c565((u32)s[2 * i] << 8 | s[2 * i + 1]); break;
            case 5: v = c5a3((u32)s[2 * i] << 8 | s[2 * i + 1]); break;
            case 8: v = pal(tl, s[i >> 1] >> (i & 1 ? 0 : 4) & 15); break;
            case 9: v = pal(tl, s[i]); break;
            case 10: v = pal(tl, ((u32)s[2 * i] << 8 | s[2 * i + 1]) & 0x3fff); break;
            default: v = 0xffff00ff;
            }
            PUT(x, y, v);
        }
        s += 32;
    }
}

static u32 new_texture(u32 addr) {
    if (ntex == MAXTEX) { command(C_RESET); ntex = 0; memset(tex_head, 0, sizeof tex_head); }
    u32 id = ntex++;
    memset(&texs[id], 0, sizeof texs[0]);
    u32 b = tex_bucket(addr);
    tex_next[id] = tex_head[b];
    tex_head[b] = (u16)(id + 1);
    return id;
}

/* The slot holding what the game has bound to MAP, loading it if its bytes changed. */
static u32 texture(u32 map, u32 *w, u32 *h, u32 *sampler, int *both) {
    u32 b = map < 4 ? 0x80 + map : 0xa0 + map - 4;
    u32 i0 = g_bp[b + 8], addr = (g_bp[b + 0x14] & 0x1fffff) << 5, f = i0 >> 20 & 15, m0 = g_bp[b], m1 = g_bp[b + 4];
    *w = (i0 & 0x3ff) + 1; *h = (i0 >> 10 & 0x3ff) + 1; *sampler = m0 & 0xff; *both = 0;
    u32 pal_fmt = f >= 8 && f <= 10, tl = pal_fmt ? g_bp[b + 0x18] & 0xfff : 0;
    u32 levels = (m0 >> 5 & 3) ? ((m1 >> 8 & 255) + 15) / 16 + 1 : 1;
    u32 most = 1; while ((*w >> most) || (*h >> most)) most++;
    if (levels > most) levels = most;
    u32 bytes = 0, id = NO_TEXTURE;
    for (u32 l = 0; l < levels; l++) bytes += level_bytes(*w >> l ? *w >> l : 1, *h >> l ? *h >> l : 1, f);
    if (addr + bytes > (24u << 20)) return NO_TEXTURE;
    const u8 *src = g_mem + 0x80000000u + addr;
    for (u16 hb = tex_head[tex_bucket(addr)]; hb; hb = tex_next[hb - 1]) {
        u32 i = (u32)(hb - 1);
        Tex *k = &texs[i];
        if (k->addr == addr && (k->efb || (k->w == *w && k->h == *h && k->fmt == f && k->tlut == tl && k->levels >= levels))) { id = i; if (k->efb) break; }
    }
    if (id != NO_TEXTURE && texs[id].efb) {
        Tex *t = &texs[id];
        if (t->seen != field_no) { t->seen = field_no; if (hash_bytes(src, 256) != t->hash) t->efb = 0, t->w = 0; }
        if (t->efb) { *sampler = (m0 & 0x1f) | 4 << 5; *both = t->both; return id; }
        id = NO_TEXTURE;
    }
    if (id == NO_TEXTURE || texs[id].seen != field_no || (pal_fmt && texs[id].tlut_ver != g_tlut_version)) {
        u64 hs = hash_bytes(src, bytes);
        if (pal_fmt) { u32 at = (tl & 0x3ff) << 9, n = f == 8 ? 32 : 512; if (at + n <= sizeof g_tmem_tlut) hs ^= hash_bytes(g_tmem_tlut + at, n) * 31; }
        if (id != NO_TEXTURE && texs[id].hash != hs && texs[id].used == list_no) { texs[id].w = 0; id = NO_TEXTURE; }
        if (id == NO_TEXTURE) { id = new_texture(addr); texs[id] = (Tex){ .addr = addr, .w = *w, .h = *h, .fmt = f, .tlut = tl, .levels = levels, .hash = ~hs }; }
        Tex *t = &texs[id];
        t->seen = field_no;
        t->tlut_ver = g_tlut_version;
        if (t->hash != hs) {
            t->hash = hs;
            Cmd *c = command(C_UPLOAD);
            c->up.tex = (u16)id; c->up.levels = (u16)levels; c->up.w = *w; c->up.h = *h; c->up.at = L->px.n;
            for (u32 l = 0; l < levels; l++) {
                u32 lw = *w >> l ? *w >> l : 1, lh = *h >> l ? *h >> l : 1;
                decode_tex(src, lw, lh, f, tl, (u32 *)blob_add(&L->px, lw * lh * 4));
                src += level_bytes(lw, lh, f);
            }
        }
    }
    texs[id].used = list_no;
    return id;
}

/* ---- shader generation ---- */
#define UNIFORMS "layout(std140) uniform Batch { mat4 proj[2]; vec4 cliprect[2]; vec4 k_[4]; vec4 reg_[4]; vec4 ts[8]; vec4 su[8]; vec4 fogc; vec4 fogp; vec4 indm[6]; vec4 inds[4]; ivec4 aref; ivec4 flags; };\n"
static char sh[65536]; static int shn;
#define E(...) (shn += snprintf(sh + shn, sizeof sh - (size_t)shn, __VA_ARGS__))

static void swz(char *o, u32 table, const FKey *k) {
    u32 a = k->ksel[2 * table], b = k->ksel[2 * table + 1];
    static const char n[] = "rgba";
    o[0] = n[a & 3]; o[1] = n[a >> 2 & 3]; o[2] = n[b & 3]; o[3] = n[b >> 2 & 3]; o[4] = 0;
}
static void konst(char *o, u32 sel, int alpha) {
    static const char *frac[8] = { "255", "223", "191", "159", "128", "96", "64", "32" };
    if (sel < 8) sprintf(o, alpha ? "%s" : "ivec3(%s)", frac[sel]);
    else if (sel < 12) strcpy(o, "0");
    else if (sel < 16) sprintf(o, "k[%u].rgb", sel - 12);
    else sprintf(o, alpha ? "k[%u].%c" : "ivec3(k[%u].%c)", sel & 3, "rgba"[(sel - 16) >> 2]);
    if (sel >= 8 && sel < 12 && !alpha) strcpy(o, "ivec3(0)");
    if (sel >= 12 && sel < 16 && alpha) strcpy(o, "0");
}

static void combine(u32 e, int alpha, const char *dst, const char *a, const char *b, const char *c, const char *d) {
    const char *T = alpha ? "int" : "ivec3", *S = alpha ? "a" : "rgb";
    u32 bias = e >> 16 & 3, op = e >> 18 & 1, sc = e >> 20 & 3, clampit = e >> 19 & 1;
    E("{%s A=(%s)&255,B=(%s)&255,C=(%s)&255,D=%s,R;", T, a, b, c, d);
    if (bias == 3) {
        const char *cmp = op ? "==" : ">";
        if (sc == 3) { if (alpha) E("R=D+((A%sB)?C:0);", cmp); else E("R=D+ivec3(A.r%sB.r?C.r:0,A.g%sB.g?C.g:0,A.b%sB.b?C.b:0);", cmp, cmp, cmp); }
        else {
            const char *x = sc == 0 ? "ca.r%scb.r" : sc == 1 ? "(ca.r|ca.g<<8)%s(cb.r|cb.g<<8)" : "(ca.r|ca.g<<8|ca.b<<16)%s(cb.r|cb.g<<8|cb.b<<16)";
            if (!alpha) E("ca=A;cb=B;");
            E("R=D+(("); E(x, cmp); E(")?C:%s(0));", T);
        }
    } else {
        E("C=C+(C>>7);R=((A*(256-C)+B*C)%s", sc == 1 ? "*2" : sc == 2 ? "*4" : "");
        E("+128)>>8;R=%sR;", op ? "-" : "");
        E("R=(D%s)%s+R;", bias == 1 ? "+128" : bias == 2 ? "-128" : "", sc == 1 ? "*2" : sc == 2 ? "*4" : "");
        if (sc == 3) E("R=R>>1;");
    }
    E("%s.%s=clamp(R,%s,%s);}\n", dst, S, clampit ? "0" : "-1024", clampit ? "255" : "1023");
}

static const char *cmpf(u32 f, const char *r) {
    static char o[2][64]; static int i; char *s = o[i ^= 1];
    static const char *ops[8] = { 0, "<", "==", "<=", ">", "!=", ">=", 0 };
    if (f == 0) return "false"; if (f == 7) return "true";
    sprintf(s, "(al%s%s)", ops[f], r); return s;
}


static void channel(const VKey *k, u32 c, u32 base) {
    char raw[4];
    if (k->layout & (c ? AT_C1 : AT_C0)) sprintf(raw, "c%u", c); else strcpy(raw, "one");
    if (c >= k->nchan) { E("o%u=%s;\n", c, raw); return; }
    for (u32 a = 0; a < 2; a++) {
        u32 ctl = k->ctl[2 * c + a];
        const char *S = a ? "a" : "rgb";
        char mat[24], amb[24];
        if (ctl & 1) strcpy(mat, raw); else sprintf(mat, "R(b+%u)", base + 1);
        if (ctl >> 6 & 1) strcpy(amb, raw); else sprintf(amb, "R(b+%u)", base);
        if (!(ctl & 2)) { E("o%u.%s=%s.%s;\n", c, S, mat, S); continue; }
        E("acc=%s;", amb);
        u32 mask = (ctl >> 2 & 15) | (ctl >> 11 & 15) << 4;
        for (u32 l = 0; l < 8; l++) if (mask >> l & 1) E("acc+=light(lb+%u,%u,%u,V,N);", 5 * l, ctl >> 7 & 3, ctl >> 9 & 3);
        E("o%u.%s=(%s*clamp(acc,0.0,1.0)).%s;\n", c, S, mat, S);
    }
}

static char *vertex_source(const VKey *k, u32 cols, u32 tcs) {
    u32 ly = k->layout, mem = ly & (AT_PM | AT_TM);
    shn = 0;
    E("precision highp float; precision highp int;\n" UNIFORMS
      "layout(std140) uniform View { mat4 view; mat4 hud_proj[2]; mat4 scope_proj; vec4 portal[8]; vec4 cut_plane; vec4 luigi_eye; ivec4 view_mode; }; uniform highp sampler2D data;\n"
      "layout(location=0) in vec3 pos; layout(location=1) in uint blk;\n");
    if (ly & AT_PM) E("layout(location=2) in uvec4 pmi;\n");
    if (ly & AT_NRM) E("layout(location=3) in vec3 nrm;\n");
    if (ly & AT_NBT) E("layout(location=4) in vec3 bin; layout(location=5) in vec3 tan_;\n");
    if (ly & AT_C0) E("layout(location=6) in vec4 c0;\n");
    if (ly & AT_C1) E("layout(location=7) in vec4 c1;\n");
    if (ly & AT_TM) E("layout(location=8) in uvec4 tma; layout(location=9) in uvec4 tmb;\n");
    for (u32 i = 0; i < ly >> AT_TC_SHIFT; i++) E("layout(location=%u) in vec4 uv%u;\n", 10 + i, i);
    for (u32 i = 0; i < 2; i++) if (cols >> i & 1) E("out vec4 col%u;\n", i);
    for (u32 i = 0; i < 8; i++) if (tcs >> i & 1) E("out vec3 tc%u;\n", i);
    E("flat out float eye; out float v_cut; out vec3 v_pos_head; out float gl_ClipDistance[8];\n"
      "vec4 R(int i){ return texelFetch(data, ivec2(i&1023,i>>10), 0); }\n"
      "vec3 M(int i, vec3 v){ vec4 p=vec4(v,1.0); return vec3(dot(R(i),p),dot(R(i+1),p),dot(R(i+2),p)); }\n"
      "vec3 unit(vec3 v){ float l=length(v); return l>0.0 ? v/l : v; }\n"
      "vec4 light(int i,int df,int af,vec3 V,vec3 N){ vec3 A=R(i+1).xyz,K=R(i+2).xyz,P=R(i+3).xyz,D=R(i+4).xyz,l=P-V; float att=1.0;\n"
      "if(af==3){ float d2=dot(l,l),d=sqrt(d2); if(d>0.0) l/=d; float c=max(0.0,dot(l,D)),den=K.x+K.y*d+K.z*d2; att=max(0.0,A.x+A.y*c+A.z*c*c)/(den!=0.0?den:1.0); }\n"
      "else if(af==1){ l=unit(P); float c=dot(N,l)>=0.0?max(0.0,dot(N,D)):0.0,den=K.x+K.y*c+K.z*c*c; att=max(0.0,A.x+A.y*c+A.z*c*c)/(den!=0.0?den:1.0); }\n"
      "else l=unit(l);\n"
      "float f=df==0?1.0:dot(N,l); if(df==2) f=max(0.0,f); return att*f*R(i); }\n"
      "void main(){ int b=int(blk); vec4 h=R(b),acc,one=vec4(1.0); int lb=int(h.x); vec4 o0,o1;\n");
    if (mem) {
        E("int pm=%s, pr=b+1+pm, nr=b+65+(pm&31);\n", ly & AT_PM ? "int(pmi.x)" : "int(h.y)");
    } else E("int pr=b+1, nr=b+4;\n");
    E("vec3 V=M(pr,pos), N=vec3(0.0), B=N, T=N;\n");
    if (ly & AT_NRM) E("mat3 nm=mat3(R(nr).xyz,R(nr+1).xyz,R(nr+2).xyz); N=unit(nrm*nm);\n");
    if (ly & AT_NBT) E("B=bin*nm; T=tan_*nm;\n");
    u32 at = 1 + (mem ? 96 : 6), color_at = at;
    for (u32 t = 0; t < k->ng; t++) if (!(k->texgen[t] >> 4 & 7)) color_at += (ly & AT_TM ? 0 : 3) + (k->dual ? 3 : 0);
    channel(k, 0, color_at); channel(k, 1, color_at + 2);
    for (u32 t = 0; t < 8; t++) if (t < k->ng || tcs >> t & 1) E("vec3 q%u=vec3(0.0,0.0,1.0);\n", t);
    for (u32 t = 0; t < k->ng; t++) {
        u32 info = k->texgen[t], type = info >> 4 & 7, src = info >> 7 & 31;
        if (type == 2 || type == 3) { E("q%u.xy=o%u.rg;\n", t, type - 2); continue; }
        if (type == 1) { E("{ vec3 l=unit(R(lb+%u).xyz-V); q%u=q%u+vec3(dot(l,B),dot(l,T),0.0); }\n", 5 * (info >> 15 & 7) + 3, t, info >> 12 & 7); continue; }
        if (type) continue;
        char v[40] = "vec3(0.0,0.0,1.0)";
        if (src == 0) strcpy(v, "pos");
        else if (src == 1 && ly & AT_NRM) strcpy(v, "nrm");
        else if (src == 3 && ly & AT_NBT) strcpy(v, "bin");
        else if (src == 4 && ly & AT_NBT) strcpy(v, "tan_");
        else if (src == 1 || src == 3 || src == 4) strcpy(v, "vec3(0.0)");
        else if (src >= 5 && src < 13) { u32 i = src - 5; if (i / 2 < ly >> AT_TC_SHIFT) sprintf(v, "vec3(uv%u.%s,1.0)", i / 2, i & 1 ? "zw" : "xy"); }
        E("{ vec3 v=%s;", v);
        if (!(info >> 2 & 1)) E("v.z=1.0;");
        if (ly & AT_TM) E("q%u=M(b+1+int(%s.%c),v);", t, t < 4 ? "tma" : "tmb", "xyzw"[t & 3]); else { E("q%u=M(b+%u,v);", t, at); at += 3; }
        if (!(info >> 1 & 1)) E("q%u.z=1.0;", t);
        if (k->dual) { E("q%u=M(b+%u,%s(q%u));", t, at, k->postn >> t & 1 ? "unit" : "", t); at += 3; }
        E("}\n");
    }
    for (u32 i = 0; i < 2; i++) if (cols >> i & 1) E("col%u=o%u;\n", i, i);
    for (u32 i = 0; i < 8; i++) if (tcs >> i & 1) E("tc%u=q%u;\n", i, i);
    E("int e=gl_InstanceID; vec4 Vv=(flags.y==1 ? view*vec4(V,1.0) : vec4(V,1.0));\n"
      "vec4 p; vec2 hndc=vec2(0.0); if(flags.y==2){ vec4 g=proj[0]*vec4(V,1.0); float w=max(abs(g.w),1e-5); hndc=vec2(g.x/w,g.y/w); p=hud_proj[e]*vec4(hndc,0.0,1.0); } else p=(view_mode.x!=0 ? scope_proj : proj[e])*Vv;\n"
      "vec4 r=cliprect[e]; eye=float(e); v_pos_head=(flags.y==1) ? Vv.xyz : (flags.y==2) ? vec3(hndc,0.0) : vec3(0.0,0.0,-100.0);\n"
      "v_cut=(flags.y==1 && view_mode.z!=0) ? dot(Vv, cut_plane) : 1.0;\n"
      "gl_ClipDistance[0]=p.x-r.x*p.w; gl_ClipDistance[1]=r.y*p.w-p.x; gl_ClipDistance[2]=p.y-r.z*p.w; gl_ClipDistance[3]=r.w*p.w-p.y;\n"
      "for(int i=0;i<4;i++) gl_ClipDistance[4+i]=(flags.y==1 && view_mode.y!=0) ? dot(Vv, portal[e*4+i]) : 1.0;\n"
      "if(flags.x==1 || view_mode.x!=0){ for(int i=0;i<8;i++) gl_ClipDistance[i]=1.0; v_cut=1.0; } else p.x=0.5*p.x+(eye-0.5)*p.w;\n"
      "gl_Position=(flags.y==2) ? vec4(p.x,-p.y,p.z,p.w) : vec4(p.x,-p.y,p.z*2.0+p.w,p.w); }\n");
    return strdup(sh);
}

#define PROG_SLOTS 8192
static struct { Key key; u16 id; } prog_table[PROG_SLOTS];
static u32 nprog;

static u32 program(void) {
    Key key; memset(&key, 0, sizeof key);
    key.v = vkey;
    u32 n = (g_bp[0] >> 10 & 15) + 1, ni = g_bp[0] >> 16 & 7;
    FKey k; memset(&k, 0, sizeof k);
    k.gen = g_bp[0] & 0x73c0f;
    for (u32 i = 0; i < n; i++) { k.order[i / 2] = g_bp[0x28 + i / 2]; k.cenv[i] = g_bp[0xc0 + 2 * i]; k.aenv[i] = g_bp[0xc1 + 2 * i]; if (ni) k.ind[i] = g_bp[0x10 + i]; }
    for (int i = 0; i < 8; i++) k.ksel[i] = g_bp[0xf6 + i];
    k.alpha = g_bp[0xf3] >> 16; k.fog = g_bp[0xf1] >> 20 & 15; k.iref = ni ? g_bp[0x27] : 0;
    key.f = k;
    u32 slot = (u32)(hash_bytes((const u8 *)&key, sizeof key) >> 20) % PROG_SLOTS;
    for (; prog_table[slot].id; slot = (slot + 1) % PROG_SLOTS) if (!memcmp(&prog_table[slot].key, &key, sizeof key)) return prog_table[slot].id;
    if (nprog + 1 >= MAXPROG) { fprintf(stderr, "too many shaders\n"); exit(6); }

    static const char *CI[16] = { "prev.rgb", "prev.aaa", "r0.rgb", "r0.aaa", "r1.rgb", "r1.aaa", "r2.rgb", "r2.aaa", "tex.rgb", "tex.aaa", "ras.rgb", "ras.aaa", "ivec3(255)", "ivec3(128)", "kc", "ivec3(0)" };
    static const char *AI[8] = { "prev.a", "r0.a", "r1.a", "r2.a", "tex.a", "ras.a", "ka", "0" };
    static const char *RG[4] = { "prev", "r0", "r1", "r2" };
    shn = 0;
    E("void main(){ ivec4 k[4]; for(int i=0;i<4;i++) k[i]=ivec4(k_[i]);\n"
      "ivec4 prev=ivec4(reg_[0]),r0=ivec4(reg_[1]),r1=ivec4(reg_[2]),r2=ivec4(reg_[3]),tex=ivec4(255),ras=ivec4(0); ivec3 kc=ivec3(0),ca=ivec3(0),cb=ivec3(0); int ka=0; vec2 uv=vec2(0.0),lastuv=vec2(0.0);\n");
    for (u32 i = 0; i < ni; i++) {
        u32 m = k.iref >> (6 * i) & 7, c = k.iref >> (6 * i + 3) & 7;
        E("vec3 ind%u = tap(tx[%u], ts[%u], texel(tc%u,su[%u].xy)*inds[%u].xy).abg*255.0;\n", i, m, m, c, c, i);
    }
    for (u32 i = 0; i < n; i++) {
        u32 o = k.order[i / 2] >> (i & 1 ? 12 : 0), map = o & 7, tc = o >> 3 & 7, en = o >> 6 & 1, ch = o >> 7 & 7, ce = k.cenv[i], ae = k.aenv[i];
        char s[8], kc[40], ka[40];
        u32 ks = k.ksel[i / 2] >> (i & 1 ? 14 : 4);
        konst(kc, ks & 31, 0); konst(ka, ks >> 5 & 31, 1);
        E("kc=%s; ka=%s;\n", kc, ka);
        swz(s, ae & 3, &k);
        if (ch < 2) E("ras=ivec4(col%u*255.0+0.5).%s;\n", ch, s); else E("ras=ivec4(0);\n");
        u32 in = k.ind[i];
        if ((k.gen & 15) || en) E("uv=texel(tc%u,su[%u].xy);\n", tc, tc);
        if (in) {
            u32 bt = in & 3, fmt = in >> 2 & 3, bias = in >> 4 & 7, mid = in >> 9 & 15, sw = in >> 13 & 7, tw = in >> 16 & 7, add = in >> 20 & 1;
            static const char *wr[8] = { "", "256.0", "128.0", "64.0", "32.0", "16.0", "1.0", "1.0" };
            E("{vec2 b=uv,off=vec2(0.0);");
            if (mid && bt < ni) {
                static const float mk[4] = { 255, 31, 15, 7 };
                E("vec3 q=%s", fmt ? "floor(" : ""); E("ind%u", bt); if (fmt) E("/%.1f)", 256.0f / (mk[fmt] + 1));
                float bv = fmt ? 1 : -128;
                E("+vec3(%.1f,%.1f,%.1f);", bias & 1 ? bv : 0, bias & 2 ? bv : 0, bias & 4 ? bv : 0);
                u32 mi = (mid & 3) - 1, mt = mid >> 2;
                if (mt == 0) E("off=vec2(dot(indm[%u].xyz,q),dot(indm[%u].xyz,q));", 2 * mi, 2 * mi + 1);
                else E("off=b*q.%c*indm[%u].w/256.0;", mt == 1 ? 'x' : 'y', 2 * mi);
            }
            if (sw) { if (sw >= 6) E("b.x=0.0;"); else E("b.x=mod(b.x,%s);", wr[sw]); }
            if (tw) { if (tw >= 6) E("b.y=0.0;"); else E("b.y=mod(b.y,%s);", wr[tw]); }
            E("uv=b+off%s;}\n", add ? "+lastuv" : "");
        }
        E("lastuv=uv;\n");
        swz(s, ae >> 2 & 3, &k);
        if (en) E("tex=ivec4(tap(tx[%u],ts[%u],uv)*255.0+0.5).%s;\n", map, map, s); else E("tex=ivec4(255);\n");
        E("{ivec4 nx=%s;\n", RG[ce >> 22 & 3]);
        E("ivec4 na=%s;\n", RG[ae >> 22 & 3]);
        combine(ce, 0, "nx", CI[ce >> 12 & 15], CI[ce >> 8 & 15], CI[ce >> 4 & 15], CI[ce & 15]);
        if ((ae >> 16 & 3) == 3 && (ce >> 16 & 3) != 3) E("ca=(%s)&255;cb=(%s)&255;", CI[ce >> 12 & 15], CI[ce >> 8 & 15]);
        combine(ae, 1, "na", AI[ae >> 13 & 7], AI[ae >> 10 & 7], AI[ae >> 7 & 7], AI[ae >> 4 & 7]);
        E("%s.rgb=nx.rgb; %s.a=na.a;}\n", RG[ce >> 22 & 3], RG[ae >> 22 & 3]);
    }
    const char *cd = RG[k.cenv[n - 1] >> 22 & 3], *ad = RG[k.aenv[n - 1] >> 22 & 3];
    E("ivec3 rc=%s.rgb&255; int al=%s.a&255;\n", cd, ad);
    u32 lg = k.alpha >> 6 & 3, f0 = k.alpha & 7, f1 = k.alpha >> 3 & 7;
    static const char *lo[4] = { "(%s&&%s)", "(%s||%s)", "(%s!=%s)", "(%s==%s)" };
    if (!(f0 == 7 && f1 == 7)) { E("if(!"); E(lo[lg], cmpf(f0, "aref.x"), cmpf(f1, "aref.y")); E(") discard;\n"); }
    E("vec3 fc=vec3(rc)/255.0;\n");
    if (k.fog >> 1) {
        u32 ft = k.fog >> 1;
        E("{float z=gl_FragCoord.z; float ze=%s; float fg=clamp(ze-fogp.z,0.0,1.0);\n", k.fog & 1 ? "fogp.x*z" : "fogp.x/(fogp.y-z)");
        if (ft == 4) E("fg=1.0-exp2(-8.0*fg);"); else if (ft == 5) E("fg=1.0-exp2(-8.0*fg*fg);"); else if (ft == 6) E("fg=exp2(-8.0*(1.0-fg));"); else if (ft == 7) E("fg=1.0-fg;fg=exp2(-8.0*fg*fg);");
        E("fc=mix(fc,fogc.rgb,fg);}\n");
    }
    E("if(v_cut<0.0) discard;\n"
      "if(flags.y==2 && (abs(v_pos_head.x)>0.99 || abs(v_pos_head.y)>0.99)) discard;\n"
      "if(flags.y==1 && view_mode.w!=0 && v_pos_head.z>-50.0){\n"
      "  vec3 L=luigi_eye.xyz; float ll=dot(L,L);\n"
      "  if(ll>0.01){ float t=dot(v_pos_head,L)/ll; if(t>0.05 && t<0.93){ vec3 d=v_pos_head-t*L; float rad=luigi_eye.w*(1.0-0.45*t); if(dot(d,d)<rad*rad) discard; } }\n"
      "}\n"
      "frag=vec4(fc,(flags.x==2 && flags.z==1) ? 1.0 : (flags.x==2 && flags.z==2) ? efb_a : float(al)/255.0);\n}\n");

    static char fs[70000];
    u32 cols = 0, tcs = 0;
    int at = sprintf(fs, "precision highp float; precision highp int; precision highp sampler2D;\n" UNIFORMS
        "layout(std140) uniform View { mat4 view; mat4 hud_proj[2]; mat4 scope_proj; vec4 portal[8]; vec4 cut_plane; vec4 luigi_eye; ivec4 view_mode; };\n"
        "uniform sampler2D tx[8]; out vec4 frag; flat in float eye; in float v_cut; in vec3 v_pos_head;\n");
    for (u32 i = 0; i < 2; i++) { char name[8]; sprintf(name, "col%u", i); if (strstr(sh, name)) { cols |= 1u << i; at += sprintf(fs + at, "in vec4 col%u;\n", i); } }
    for (u32 i = 0; i < 8; i++) { char name[8]; sprintf(name, "tc%u", i); if (strstr(sh, name)) { tcs |= 1u << i; at += sprintf(fs + at, "in vec3 tc%u;\n", i); } }
    at += sprintf(fs + at, "float efb_a=1.0;\nvec2 texel(vec3 t, vec2 s){ return (t.z==0.0 ? t.xy : t.xy/t.z)*s; }\n"
        "vec4 tap(sampler2D s, vec4 z, vec2 uv){ uv/=z.xy; if(z.z!=0.0){ uv.x=(clamp(uv.x,0.0,1.0)+eye)*0.5; vec4 c=texture(s,uv); efb_a=c.a; return c; } return texture(s,uv); }\n");
    snprintf(fs + at, sizeof fs - (size_t)at, "%s", sh);
    u32 id = ++nprog;
    g_source[id].fs = strdup(fs);
    g_source[id].vs = vertex_source(&vkey, cols, tcs);
    prog_table[slot].key = key; prog_table[slot].id = (u16)id;
    return id;
}

static float s11(u32 v) { return (float)((s32)(v << 21) >> 21); }
static float f20(u32 v) { return fu((v >> 19 & 1) << 31 | (v >> 11 & 255) << 23 | (v & 0x7ff) << 12); }

/* In stereo a batch is part of the 3D world, a full-screen effect, a HUD panel, or a mono offscreen pass (shadow map / mirror). */
enum { WORLD, FULL, PANEL, OFFSCREEN } layer;
#define PANEL_DISTANCE 2.0f
#define PANEL_HALF_W 1.0f
#define PANEL_HALF_H 0.75f

static float ortho_lo[2], ortho_hi[2]; /* extent of the batch when it is drawn flat */

static int is_offscreen_3d(void) {
    float xs = xff(0x101a), ys = fabsf(xff(0x101b));
    if (xs < 300 || ys < 200) return 1;
    float px = fabsf(xff(0x1020)), py = fabsf(xff(0x1022));
    float asp = px > 1e-4f ? py / px : 0.0f;
    if (px < 0.4f || px > 3.5f || py < 0.5f || py > 4.5f || asp < 1.15f || asp > 1.55f) return 1;
    if (!(vkey.layout & AT_PM)) {
        u32 pm = g_cp[0x30] & 63;
        float m0 = xff(4*pm+0), m1 = xff(4*pm+1), m2 = xff(4*pm+2);
        float m4 = xff(4*pm+4), m5 = xff(4*pm+5), m6 = xff(4*pm+6);
        float m8 = xff(4*pm+8), m9 = xff(4*pm+9), m10 = xff(4*pm+10);
        float det = m0*(m5*m10 - m6*m9) - m1*(m4*m10 - m6*m8) + m2*(m4*m9 - m5*m8);
        if (det < -0.2f) return 1; /* Reflected Mirror Room pass! */
    }
    return 0;
}

static void choose_layer(void) {
    float xs = xff(0x101a), ys = fabsf(xff(0x101b));
    if (g_xf[0x1026] == 0) {
        layer = is_offscreen_3d() ? OFFSCREEN : WORLD;
        return;
    }
    layer = PANEL;
    if (xs < 300 || ys < 200) return;
    float lo[2], hi[2];
    for (u32 k = 0; k < 2; k++) {
        float a = ortho_lo[k] * xff(0x1020 + 2 * k) + xff(0x1021 + 2 * k), b = ortho_hi[k] * xff(0x1020 + 2 * k) + xff(0x1021 + 2 * k);
        lo[k] = fminf(a, b); hi[k] = fmaxf(a, b);
    }
    if (lo[0] < -0.98f && lo[1] < -0.98f && hi[0] > 0.98f && hi[1] > 0.98f) layer = FULL;
}

/* Maps the console's 640x480 screen, in -1..1, onto one eye's image: out = scale * in + offset. */
static void panel_map(float *scale, float *offset) {
    Fov f = g_vrs.fov[cur_eye];
    float w = f.left + f.right, h = f.up + f.down;
    scale[0] = 2 * PANEL_HALF_W / PANEL_DISTANCE / w;
    scale[1] = 2 * PANEL_HALF_H / PANEL_DISTANCE / h;
    offset[0] = (f.left - f.right - 2 * g_vrs.eye_x[cur_eye] / PANEL_DISTANCE) / w;
    offset[1] = (f.down - f.up) / h;
}

static void eye_projection(float *m) {
    Fov f = g_vrs.fov[cur_eye];
    if (layer == WORLD) {
        float w = f.left + f.right, h = f.up + f.down, cz = hands_camera_zoom();
        float near_m = 0.05f, far_m = 250.0f;
        m[0] = 2 * cz / w; m[8] = (f.right - f.left) / w; m[12] = -g_vrs.eye_x[cur_eye] * m[0];
        m[5] = 2 * cz / h; m[9] = (f.up - f.down) / h;
        m[10] = -near_m / (far_m - near_m);
        m[14] = -far_m * near_m / (far_m - near_m);
    } else if (layer == OFFSCREEN) {
        /* Keep original GameCube perspective projection mapped 1:1 to its viewport for mono EFB copies (shadow map, mirror). */
        float v[2] = { xff(0x101a) / 320.0f, fabsf(xff(0x101b)) / 240.0f };
        float at[2] = { (xff(0x101d) - 342.0f) / 320.0f - 1.0f, 1.0f - (xff(0x101e) - 342.0f) / 240.0f };
        for (int c = 0; c < 4; c++) for (int k = 0; k < 2; k++)
            m[4 * c + k] = m[4 * c + k] * v[k] + m[4 * c + 3] * at[k];
    } else if (layer == PANEL) {
        float v[2] = { xff(0x101a) / 320.0f, fabsf(xff(0x101b)) / 240.0f };
        float at[2] = { (xff(0x101d) - 342.0f) / 320.0f - 1.0f, 1.0f - (xff(0x101e) - 342.0f) / 240.0f };
        int vm = settings_value(S_VIEW);
        if (vm == VIEW_DOLLHOUSE || vm == VIEW_WINDOW) {
            /* World-anchored AR HUD: map GameCube 2D coords to [-1..1] NDC; gpu.c projects via hud_proj[e]. */
            for (int c = 0; c < 4; c++) for (int k = 0; k < 2; k++)
                m[4 * c + k] = m[4 * c + k] * v[k] + m[4 * c + 3] * at[k];
        } else {
            float s[2], o[2];
            panel_map(s, o);
            for (int c = 0; c < 4; c++) for (int k = 0; k < 2; k++)
                m[4 * c + k] = m[4 * c + k] * v[k] * s[k] + m[4 * c + 3] * (at[k] * s[k] + o[k]);
        }
    }
}

static void fill_batch(Batch *u, Draw *d) {
    memset(u, 0, sizeof *u);
    float P[6];
    for (u32 i = 0; i < 6; i++) P[i] = xff(0x1020 + i);
    if (g_xf[0x1026] == 0 && xff(0x101a) >= 300 && fabsf(xff(0x101b)) >= 200) scenery = field_no;
    if (stereo) choose_layer(); else layer = PANEL;
    float x0 = (float)(g_bp[0x20] >> 12 & 0x7ff) - 342, y0 = (float)(g_bp[0x20] & 0x7ff) - 342;
    float x1 = (float)(g_bp[0x21] >> 12 & 0x7ff) - 341, y1 = (float)(g_bp[0x21] & 0x7ff) - 341;
    for (cur_eye = 0; cur_eye < (stereo ? 2 : 1); cur_eye++) {
        float *m = u->proj[cur_eye], *r = u->clip[cur_eye];
        m[0] = P[0]; m[5] = P[2]; m[10] = P[4]; m[14] = P[5];
        if (g_xf[0x1026] == 0) { m[8] = P[1]; m[9] = P[3]; m[11] = -1; } else { m[12] = P[1]; m[13] = P[3]; m[15] = 1; }
        if (!stereo) break;
        eye_projection(m);
        r[0] = r[2] = -1; r[1] = r[3] = 1;
        if (layer == PANEL) {
            int vm = settings_value(S_VIEW);
            if (vm != VIEW_DOLLHOUSE && vm != VIEW_WINDOW) {
                float s[2], o[2];
                panel_map(s, o);
                r[0] = clampf((x0 / 320 - 1) * s[0] + o[0], -1, 1); r[1] = clampf((x1 / 320 - 1) * s[0] + o[0], -1, 1);
                r[2] = clampf((1 - y1 / 240) * s[1] + o[1], -1, 1); r[3] = clampf((1 - y0 / 240) * s[1] + o[1], -1, 1);
            }
        }
    }
    int vm = settings_value(S_VIEW);
    u->flags[0] = stereo ? 2 : 1;
    u->flags[1] = !stereo ? 0 : (layer == WORLD) ? 1 : (layer == PANEL && (vm == VIEW_DOLLHOUSE || vm == VIEW_WINDOW)) ? 2 : 0;
    float xs = xff(0x101a), ys = fabsf(xff(0x101b)), zs = xff(0x101c), xo = xff(0x101d), yo = xff(0x101e), zo = xff(0x101f);
    if (stereo) d->view = d->scissor = (Rect){ 0, 0, (s16)(2 * g_eye_w), (s16)g_eye_h };
    else {
        d->view = (Rect){ (s16)lrintf((xo - 342 - xs) * FLAT_SCALE), (s16)lrintf((yo - 342 - ys) * FLAT_SCALE), (s16)lrintf(2 * xs * FLAT_SCALE), (s16)lrintf(2 * ys * FLAT_SCALE) };
        d->scissor = (Rect){ (s16)(x0 * FLAT_SCALE), (s16)(y0 * FLAT_SCALE), x1 > x0 ? (s16)((x1 - x0) * FLAT_SCALE) : 0, y1 > y0 ? (s16)((y1 - y0) * FLAT_SCALE) : 0 };
    }
    d->znear = clampf((zo - zs) / 16777216.0f, 0, 1); d->zfar = clampf(zo / 16777216.0f, 0, 1);
    for (u32 i = 0; i < 4; i++) {
        u32 a = g_konst[2 * i], b = g_konst[2 * i + 1], c = g_bp[0xe0 + 2 * i], e = g_bp[0xe1 + 2 * i];
        u->k[i][0] = a & 255; u->k[i][3] = a >> 12 & 255; u->k[i][2] = b & 255; u->k[i][1] = b >> 12 & 255;
        u->reg[i][0] = s11(c); u->reg[i][3] = s11(c >> 12); u->reg[i][2] = s11(e); u->reg[i][1] = s11(e >> 12);
    }
    u->aref[0] = g_bp[0xf3] & 255; u->aref[1] = g_bp[0xf3] >> 8 & 255;
    u32 fc = g_bp[0xf2];
    u->fogc[0] = (fc >> 16 & 255) / 255.0f; u->fogc[1] = (fc >> 8 & 255) / 255.0f; u->fogc[2] = (fc & 255) / 255.0f;
    float fa = f20(g_bp[0xee]), fb = (float)(g_bp[0xef] & 0xffffff) / 16777215.0f, sc = ldexpf(1, (int)(g_bp[0xf0] & 31) - 1);
    int flat_fog = g_bp[0xf1] >> 20 & 1;
    u->fogp[0] = flat_fog ? fa : fa / sc; u->fogp[1] = flat_fog ? 0 : fb / sc; u->fogp[2] = f20(g_bp[0xf1]);
    for (u32 i = 0; i < 3; i++) {
        u32 a = g_bp[6 + 3 * i], b = g_bp[7 + 3 * i], c = g_bp[8 + 3 * i];
        float whole = ldexpf(1, (int)((a >> 22 & 3) | (b >> 22 & 3) << 2 | (c >> 22 & 3) << 4) - 17), e = whole / 1024;
        float *m = u->indm[2 * i];
        m[0] = s11(a) * e; m[1] = s11(b) * e; m[2] = s11(c) * e; m[3] = whole;
        m[4] = s11(a >> 11) * e; m[5] = s11(b >> 11) * e; m[6] = s11(c >> 11) * e;
    }
    for (u32 i = 0; i < 4; i++) { u32 v = g_bp[0x25 + i / 2] >> (i & 1 ? 8 : 0); u->inds[i][0] = 1.0f / (float)(1u << (v & 15)); u->inds[i][1] = 1.0f / (float)(1u << (v >> 4 & 15)); }
    u32 used = 0, n = (g_bp[0] >> 10 & 15) + 1, ni = g_bp[0] >> 16 & 7;
    for (u32 i = 0; i < n; i++) { u32 o = g_bp[0x28 + i / 2] >> (i & 1 ? 12 : 0); if (o >> 6 & 1) used |= 1u << (o & 7); }
    for (u32 i = 0; i < ni; i++) used |= 1u << (g_bp[0x27] >> (6 * i) & 7);
    for (u32 i = 0; i < 8; i++) {
        u->su[i][0] = (float)((g_bp[0x30 + 2 * i] & 0xffff) + 1); u->su[i][1] = (float)((g_bp[0x31 + 2 * i] & 0xffff) + 1);
        u->texsize[i][0] = u->texsize[i][1] = 1;
        d->tex[i] = NO_TEXTURE;
        if (!(used >> i & 1)) continue;
        u32 w, h, s; int both;
        d->tex[i] = (u16)texture(i, &w, &h, &s, &both); d->sampler[i] = (u16)s;
        u->texsize[i][0] = (float)w; u->texsize[i][1] = (float)h; u->texsize[i][2] = (float)both;
    }
    u32 z = g_bp[0x40], c = g_bp[0x41];
    d->cull = g_bp[0] >> 14 & 3;
    d->ztest = z & 1; d->zfunc = z >> 1 & 7; d->zwrite = z >> 4 & 1;
    d->color = c >> 3 & 1; d->alpha = c >> 4 & 1;
    d->blend = c >> 11 & 1 ? 2 : c & 1; d->src = c >> 8 & 7; d->dst = c >> 5 & 7;
    int uses_efb = 0;
    for (u32 i = 0; i < 8; i++) if (d->tex[i] != NO_TEXTURE && texs[d->tex[i]].efb) { uses_efb = 1; break; }
    u->flags[2] = (!d->blend && d->color && !uses_efb) ? 1 : (layer == FULL && uses_efb && stereo && vr_passthrough()) ? 2 : 0;
}

/* Draws that share GPU state are merged. gx.c calls render_flush before it changes a register that the batch depends on. */
static u32 batched, batch_verts, batch_vtx, batch_idx, batch_prim, block_at, seen_xf, seen_cp, seen_vat = ~0u, block_list;

void render_flush(void) {
    if (!batched) return;
    Draw d = { .count = batched, .vertex = batch_vtx, .index = batch_idx, .prim = (u8)batch_prim, .layout = (u16)vkey.layout };
    batched = 0;
    g_batches++;
    d.batch = (L->batch.n + 255) & ~255u;
    blob_add(&L->batch, d.batch - L->batch.n + (u32)sizeof(Batch));
    fill_batch((Batch *)(L->batch.p + d.batch), &d);
    /* In passthrough AR modes, skip non-EFB full-screen 2D backdrop/fade quads so the real room stays visible,
     * but KEEP EFB-texture composite quads (e.g. Foyer post-processing / flashlight bloom pass)! */
    if (stereo && layer == PANEL && (settings_value(S_VIEW) == VIEW_DOLLHOUSE || settings_value(S_VIEW) == VIEW_WINDOW) && settings_value(S_HUD) == 0) {
        L->batch.n = d.batch; return;
    }
    if (stereo && vr_passthrough() && layer == FULL) {
        int uses_efb = 0;
        for (u32 i = 0; i < 8; i++) if (d.tex[i] != NO_TEXTURE && texs[d.tex[i]].efb) { uses_efb = 1; break; }
        if (!uses_efb) { L->batch.n = d.batch; return; }
    }
    static u32 before;
    if (d.batch && !memcmp(L->batch.p + before, L->batch.p + d.batch, sizeof(Batch))) { L->batch.n = d.batch; d.batch = before; }
    before = d.batch;
    d.prog = (u16)program();
    command(C_DRAW)->d = d;
}

static void ortho_extent(const u8 *v, u32 stride, u32 count) {
    if (!batched) { ortho_lo[0] = ortho_lo[1] = 1e9f; ortho_hi[0] = ortho_hi[1] = -1e9f; }
    u32 pm = 4 * (g_cp[0x30] & 63);
    for (u32 i = 0; i < count; i++, v += stride) {
        const float *p = (const float *)v;
        for (u32 k = 0; k < 2; k++) {
            float x = xff(pm + 4 * k) * p[0] + xff(pm + 4 * k + 1) * p[1] + xff(pm + 4 * k + 2) * p[2] + xff(pm + 4 * k + 3);
            ortho_lo[k] = fminf(ortho_lo[k], x); ortho_hi[k] = fmaxf(ortho_hi[k], x);
        }
    }
}

/* Direct guest camera & static room AABB anchor (replaces the old cam_note heuristic).
 * Luigi's Mansion (USA GLME01) stores:
 *   0x803a39ac: Main camera 3x4 row-major view matrix M_view (world -> eye)
 *   0x803d8b40: Pointer to Luigi's actor struct (first 3 floats = world XYZ) */
static float s_world_focus[3];
static float s_room_top_y;
static int s_has_focus;
static float s_frame_cam_inv[12];
static int s_frame_has_cam;
static float s_room_min[3], s_room_max[3];
static u32 s_room_samples;

static int read_guest_cam_inv(float ci[12], float eye_out[3]) {
    float m[12];
    for (int i = 0; i < 12; i++) m[i] = b2f(rd32(0x803a39acu + (u32)(i * 4)));
    float l0 = m[0]*m[0] + m[1]*m[1] + m[2]*m[2];
    float l1 = m[4]*m[4] + m[5]*m[5] + m[6]*m[6];
    float l2 = m[8]*m[8] + m[9]*m[9] + m[10]*m[10];
    if (fabsf(l0 - 1.0f) > 0.05f || fabsf(l1 - 1.0f) > 0.05f || fabsf(l2 - 1.0f) > 0.05f) return 0;
    float det = m[0]*(m[5]*m[10] - m[6]*m[9]) - m[1]*(m[4]*m[10] - m[6]*m[8]) + m[2]*(m[4]*m[9] - m[5]*m[8]);
    if (det < 0.5f) return 0;
    for (int i = 0; i < 3; i++) {
        for (int j = 0; j < 3; j++) ci[4 * i + j] = m[4 * j + i];
        ci[4 * i + 3] = -(m[i] * m[3] + m[4 + i] * m[7] + m[8 + i] * m[11]);
    }
    if (eye_out) { eye_out[0] = ci[3]; eye_out[1] = ci[7]; eye_out[2] = ci[11]; }
    return 1;
}

static int read_luigi_pos(float pos[3]) {
    u32 lp = rd32(0x803d8b40u);
    if (lp < 0x80000000u || lp >= 0x817ff000u || (lp & 3u)) return 0;
    for (int i = 0; i < 3; i++) {
        pos[i] = b2f(rd32(lp + (u32)(i * 4)));
        if (!isfinite(pos[i]) || fabsf(pos[i]) > 20000.0f) return 0;
    }
    return 1;
}

static void room_bounds_note(const u8 *v, u32 stride, u32 count) {
    if (!g_vr || !s_frame_has_cam || (vkey.layout & AT_PM) || g_xf[0x1026] != 0 || count < 6 || is_offscreen_3d()) return;
    u32 pm = 4 * (g_cp[0x30] & 63);
    float mv[12];
    for (int i = 0; i < 12; i++) mv[i] = xff(pm + (u32)i);
    float l0 = mv[0]*mv[0] + mv[1]*mv[1] + mv[2]*mv[2];
    float l1 = mv[4]*mv[4] + mv[5]*mv[5] + mv[6]*mv[6];
    if (fabsf(l0 - 1.0f) > 0.05f || fabsf(l1 - 1.0f) > 0.05f || mv[5] < 0.35f) return;
    float t2 = mv[3]*mv[3] + mv[7]*mv[7] + mv[11]*mv[11];
    if (t2 < 100.0f) return;
    const float *ci = s_frame_cam_inv;
    u32 step = count > 32 ? count / 16 : 1;
    for (u32 i = 0; i < count; i += step) {
        const float *p = (const float *)(v + i * stride);
        float ex = mv[0]*p[0] + mv[1]*p[1] + mv[2]*p[2] + mv[3];
        float ey = mv[4]*p[0] + mv[5]*p[1] + mv[6]*p[2] + mv[7];
        float ez = mv[8]*p[0] + mv[9]*p[1] + mv[10]*p[2] + mv[11];
        float wx = ci[0]*ex + ci[1]*ey + ci[2]*ez + ci[3];
        float wy = ci[4]*ex + ci[5]*ey + ci[6]*ez + ci[7];
        float wz = ci[8]*ex + ci[9]*ey + ci[10]*ez + ci[11];
        float dx = wx - ci[3], dy = wy - ci[7], dz = wz - ci[11];
        if (dx*dx + dy*dy + dz*dz > 3500.0f * 3500.0f) continue;
        if (!s_room_samples) {
            s_room_min[0] = s_room_max[0] = wx;
            s_room_min[1] = s_room_max[1] = wy;
            s_room_min[2] = s_room_max[2] = wz;
        } else {
            if (wx < s_room_min[0]) s_room_min[0] = wx; if (wx > s_room_max[0]) s_room_max[0] = wx;
            if (wy < s_room_min[1]) s_room_min[1] = wy; if (wy > s_room_max[1]) s_room_max[1] = wy;
            if (wz < s_room_min[2]) s_room_min[2] = wz; if (wz > s_room_max[2]) s_room_max[2] = wz;
        }
        s_room_samples++;
    }
}

void render_draw(u32 op, const u8 *data, u32 count, u32 vsize) {
    if ((g_bp[0] >> 14 & 3) == 3 || field_no < draw_from) return;
    if (g_mtx_log) debug_draw(g_cp[0x30] & 63, count);
    static const u8 kinds[8] = { 0, 0, 0, 0, 0, 1, 1, 2 };
    u32 prim = op >> 3 & 7, vat = op & 7, kind = kinds[prim];
    if (seen_cp != g_cp_version || seen_vat != vat || seen_xf != g_xf_version || block_list != list_no) {
        if (seen_cp != g_cp_version || seen_vat != vat) read_formats(vat);
        seen_cp = g_cp_version; seen_vat = vat; seen_xf = g_xf_version;
        VKey k = vertex_key();
        if (memcmp(&k, &vkey, sizeof k)) { render_flush(); vkey = k; }
        block_at = block(&vkey);
        block_list = list_no;
    }
    if (g_vr && !s_frame_has_cam) s_frame_has_cam = read_guest_cam_inv(s_frame_cam_inv, 0);
    if (kind != batch_prim || batch_verts + count > 65535) render_flush();
    u32 layout = vkey.layout, stride = layout_stride(layout);
    if (!batched) {
        batch_prim = kind; batch_verts = 0; batch_idx = L->idx.n;
        batch_vtx = (L->vtx.n + stride - 1) / stride * stride;
        blob_add(&L->vtx, batch_vtx - L->vtx.n);
    }
    u8 *out = (u8 *)blob_add(&L->vtx, count * stride), *o = out;
    if (c_pos.n == 2) for (u32 i = 0; i < count; i++) ((float *)(o + i * stride))[2] = 0;
    floats(&c_pos, data, vsize, count, o, stride); o += 12;
    for (u32 i = 0; i < count; i++) memcpy(o + i * stride, &block_at, 4);
    o += 4;
    if (layout & AT_PM) { for (u32 i = 0; i < count; i++) { u32 v = data[i * vsize + mtx_at[0] - 1] & 63; memcpy(o + i * stride, &v, 4); } o += 4; }
    if (layout & AT_NRM) { floats(&c_nrm[0], data, vsize, count, o, stride); o += 12; }
    if (layout & AT_NBT) { floats(&c_nrm[1], data, vsize, count, o, stride); floats(&c_nrm[2], data, vsize, count, o + 12, stride); o += 24; }
    for (u32 c = 0; c < 2; c++) if (layout & (c ? AT_C1 : AT_C0)) { colors(&c_col[c], data, vsize, count, o, stride); o += 4; }
    if (layout & AT_TM) {
        for (u32 t = 0; t < 8; t++) {
            u8 fixed = t < 4 ? g_cp[0x30] >> (6 + 6 * t) & 63 : g_cp[0x40] >> (6 * (t - 4)) & 63;
            for (u32 i = 0; i < count; i++) o[i * stride + t] = mtx_at[t + 1] ? data[i * vsize + mtx_at[t + 1] - 1] & 63 : fixed;
        }
        o += 8;
    }
    for (u32 t = 0; t < 2 * (layout >> AT_TC_SHIFT); t++, o += 8) {
        if (!c_tc[t].mode || c_tc[t].n == 1) for (u32 i = 0; i < count; i++) memset(o + i * stride, 0, 8);
        if (c_tc[t].mode) floats(&c_tc[t], data, vsize, count, o, stride);
    }
    if (stereo && g_xf[0x1026]) ortho_extent(out, stride, count);
    else if (g_vr && !g_xf[0x1026]) room_bounds_note(out, stride, count);

    static const u8 per[8] = { 0, 0, 1, 3, 3, 1, 2, 1 };
    u32 most = prim < 2 ? count / 4 * 6 : count * per[prim], base = batch_verts, n = 0;
    u16 *x = (u16 *)blob_add(&L->idx, most * 2);
#define T(a, b, c) (x[n++] = (u16)(base + (a)), x[n++] = (u16)(base + (b)), x[n++] = (u16)(base + (c)))
    switch (prim) {
    case 0: case 1: for (u32 i = 0; i + 3 < count; i += 4) { T(i, i + 1, i + 2); T(i, i + 2, i + 3); } break;
    case 2: for (u32 i = 0; i + 2 < count; i += 3) T(i, i + 1, i + 2); break;
    case 3: for (u32 i = 0; i + 2 < count; i++) { if (i & 1) T(i + 1, i, i + 2); else T(i, i + 1, i + 2); } break;
    case 4: for (u32 i = 1; i + 1 < count; i++) T(0, i, i + 1); break;
    case 6: for (u32 i = 0; i + 1 < count; i++) { x[n++] = (u16)(base + i); x[n++] = (u16)(base + i + 1); } break;
    default: for (; n < count; n++) x[n] = (u16)(base + n); break;
    }
    L->idx.n -= (most - n) * 2;
    batch_verts += count;
    batched += n;
}

/* ---- framebuffer copies ---- */
static Rect scaled(int x, int y, int w, int h) {
    float sx = stereo ? (float)g_eye_w / 640 : FLAT_SCALE, sy = stereo ? (float)g_eye_h / 480 : FLAT_SCALE;
    int x0 = (int)((float)x * sx), y0 = (int)((float)y * sy);
    return (Rect){ (s16)x0, (s16)y0, (s16)((int)ceilf((float)(x + w) * sx) - x0), (s16)((int)ceilf((float)(y + h) * sy) - y0) };
}

static void clear_efb(Rect r) {
    u32 ar = g_bp[0x4f], gb = g_bp[0x50], c = g_bp[0x41];
    int whole = stereo && r.x == 0 && r.w >= g_eye_w;
    for (int e = 0; e < (stereo && !whole ? 2 : 1); e++) {
        Cmd *o = command(C_CLEAR);
        o->clear.r = r;
        if (whole) o->clear.r.w = (s16)(2 * g_eye_w); else o->clear.r.x = (s16)(r.x + e * g_eye_w);
        o->clear.c[0] = (ar & 255) / 255.0f; o->clear.c[1] = (gb >> 8 & 255) / 255.0f; o->clear.c[2] = (gb & 255) / 255.0f; o->clear.c[3] = (ar >> 8 & 255) / 255.0f;
        o->clear.z = (float)(g_bp[0x51] & 0xffffff) / 16777215.0f;
        o->clear.color = c >> 3 & 1; o->clear.alpha = c >> 4 & 1; o->clear.zwrite = g_bp[0x40] >> 4 & 1;
    }
}

void list_reset(List *l) {
    l->vtx.n = l->idx.n = l->consts.n = l->batch.n = l->px.n = l->cmd.n = l->ui.n = l->decor.n = 0;
    l->copies = l->shown = 0;
    if (l->px.cap > (32u << 20)) { free(l->px.p); l->px = (Blob){ 0 }; }
}

static void finish_list(void) {
    u32 whole = (L->consts.n + 16383) & ~16383u;
    blob_add(&L->consts, whole - L->consts.n);
    L->stereo = stereo; L->frame = field_no;
    L->view_mode = settings_value(S_VIEW);
    L->dollhouse_scale = g_dollhouse.scale > 0.05f ? g_dollhouse.scale : 1.0f;
    L->slice_mode = settings_value(S_SLICE);
    L->slice_h = 0.0f;
    L->has_cam = 0;
    L->has_luigi = g_vr ? read_luigi_pos(L->luigi_pos) : 0;
    float cam_eye[3] = { 0 };
    if (g_vr && read_guest_cam_inv(L->cam_inv, cam_eye)) {
        float fx, fy, fz, top_y;
        if (s_room_samples >= 16) {
            /* Anchor to the current room's static geometric center so cutscenes NEVER translate the Dollhouse! */
            fx = 0.5f * (s_room_min[0] + s_room_max[0]);
            fy = s_room_min[1] + 0.35f * (s_room_max[1] - s_room_min[1]);
            fz = 0.5f * (s_room_min[2] + s_room_max[2]);
            top_y = s_room_max[1];
        } else {
            fx = b2f(rd32(0x803a382cu));
            fy = b2f(rd32(0x803a3830u));
            fz = b2f(rd32(0x803a3834u));
            top_y = fy + 380.0f;
        }
        if (!s_has_focus) {
            s_world_focus[0] = fx; s_world_focus[1] = fy; s_world_focus[2] = fz;
            s_room_top_y = top_y;
            s_has_focus = 1;
        } else {
            float dx = fx - s_world_focus[0], dy = fy - s_world_focus[1], dz = fz - s_world_focus[2];
            float dist = sqrtf(dx * dx + dy * dy + dz * dz);
            /* Only re-anchor on real room transitions (> 520 cm shift in static room AABB center)
             * so walking around inside large rooms (Foyer, Hallways) NEVER shifts the Dollhouse or AR Window! */
            if (dist > 520.0f) {
                s_world_focus[0] = fx; s_world_focus[1] = fy; s_world_focus[2] = fz;
                s_room_top_y = top_y;
            } else if (top_y > s_room_top_y && top_y < s_room_top_y + 600.0f) {
                s_room_top_y = top_y;
            }
        }
        memcpy(L->world_focus, s_world_focus, sizeof s_world_focus);
        L->room_top_y = s_room_top_y;
        L->has_cam = 1;
    }
    s_frame_has_cam = 0;
    s_room_samples = 0;
    memcpy(L->fov, g_vrs.fov, sizeof L->fov); memcpy(L->eye_x, g_vrs.eye_x, sizeof L->eye_x);
    if (g_vr) {
        /* Anchor L->head at the world origin so 3D AR Window, Dollhouse AR, and cutscenes
         * stay fixed in your room instead of following your head. */
        L->head = (Pose){ { 0, 0, 0 }, { { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } } };
        L->centre = play_centre();
        memcpy(L->world_p, g_base_p, sizeof L->world_p);
        memcpy(L->world_m, g_base_m, sizeof L->world_m);
    } else {
        L->head = g_vrs.head;
    }
    L->vignette = stereo ? g_vignette : 0;
    L->scope.active = 0;
    if (g_vr) {
        if (stereo) hands_scope(&L->scope);
        decor_draw(&L->decor, L->view_mode, stereo, L->has_cam, L->dollhouse_scale, &g_vrs.head, field_no);
        hands_draw(&L->ui);
        settings_draw(&L->ui);
    }
    L = list_submit(L);
    list_no++;
    stereo = vr_stereo() && scenery && field_no - scenery < 6;
}

void render_copy(u32 v) {
    render_flush();
    int x = g_bp[0x49] & 0x3ff, y = g_bp[0x49] >> 10 & 0x3ff, w = (int)(g_bp[0x4a] & 0x3ff) + 1, h = (int)(g_bp[0x4a] >> 10 & 0x3ff) + 1;
    int to_screen = v >> 14 & 1;
    u32 addr = (g_bp[0x4b] & 0x1fffff) << 5;
    if (g_verbose > 1) printf("[copy %d,%d %dx%d to %08x format %x%s%s]\n", x, y, w, h, addr, v >> 3 & 15, to_screen ? " screen" : "", v >> 11 & 1 ? " clear" : "");
    Rect r = scaled(x, y, w, h);
    if (to_screen) { command(C_SHOW); L->shown = 1; }
    else {
        u32 id = NO_TEXTURE;
        for (u32 i = 0; i < ntex; i++) if (texs[i].addr == addr && texs[i].efb) id = i;
        if (id == NO_TEXTURE) id = new_texture(addr);
        Cmd *c = command(C_COPY);
        c->copy.tex = (u16)id; c->copy.half = v >> 9 & 1; c->copy.r = r;
        texs[id] = (Tex){ .addr = addr, .w = 1, .efb = 1, .both = stereo, .seen = field_no, .hash = hash_bytes(g_mem + 0x80000000u + addr, 256) };
        L->copies++;
    }
    if (v >> 11 & 1) {
        /* For sub-rect offscreen EFB copies (e.g. 250,140 140x200 shadow map), clear the full EFB so
         * no 1-pixel border hairline seam can leak into the main scene pass. */
        if (!to_screen && (w < 600 || h < 440)) clear_efb(scaled(0, 0, 640, 480));
        else clear_efb(r);
    }
    if (to_screen) finish_list();
}

void render_present(u32 frame) {
    render_flush();
    field_no++;
    vr_field();
    platform_field(frame);
}

void render_init(void) {
    static List first;
    draw_from = getenv("NF_DRAW_FROM") ? (u32)atoi(getenv("NF_DRAW_FROM")) : 0;
    L = &first;
    stereo = vr_stereo() && scenery && field_no - scenery < 6;
}
