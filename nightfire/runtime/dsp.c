/* GameCube AX DSP high-level mixer and lock-free stereo output ring buffer.
   Processes the game's standard AX command lists (160 samples = 5 ms at 32 kHz),
   decodes DSP-ADPCM / PCM16 / PCM8 from ARAM, mixes dry + AuxA/AuxB reverb busses,
   and feeds audio_pull() for SDL3 (Mac) and AAudio (Quest). */
#include "host.h"
#include <stdatomic.h>

#define AX_SAMPLES 160
#define SUB_SAMPLES 32
#define ARAM_MASK ((16u << 20) - 1u)

/* Lock-free stereo S16 ring buffer (~128 ms capacity at 32 kHz). */
#define RING_FRAMES 4096u
#define RING_MASK (RING_FRAMES - 1u)
static s16 ring[RING_FRAMES * 2];
static atomic_uint ring_r, ring_w;

u64 g_audio_blocks;
u32 g_audio_peak;

static FILE *wav_fp;
static u32 wav_bytes;

static u16 rd16_be(const u8 *p) { return (u16)((u32)p[0] << 8 | p[1]); }
static s16 rds16_be(const u8 *p) { return (s16)rd16_be(p); }
static u32 rd32_be(const u8 *p) { return (u32)p[0] << 24 | (u32)p[1] << 16 | (u32)p[2] << 8 | p[3]; }
static void wr16_be(u8 *p, u16 v) { p[0] = (u8)(v >> 8); p[1] = (u8)v; }
static void wr32_be(u8 *p, u32 v) { p[0] = (u8)(v >> 24); p[1] = (u8)(v >> 16); p[2] = (u8)(v >> 8); p[3] = (u8)v; }

static s16 clamp16(s64 v) { return v > 32767 ? 32767 : v < -32768 ? -32768 : (s16)v; }
static u16 ramp_u16(u16 v, s16 d) { s32 n = (s32)v + (s32)d; return n < 0 ? 0 : n > 0x7fff ? 0x7fff : (u16)n; }

static u8 *guest_ptr(u32 a) { return g_mem + (0x80000000u | (a & 0x01ffffffu)); }

/* ---- AX voice synthesis ---- */
static s32 main_l[AX_SAMPLES], main_r[AX_SAMPLES], main_s[AX_SAMPLES];
static s32 auxa_l[AX_SAMPLES], auxa_r[AX_SAMPLES], auxa_s[AX_SAMPLES];
static s32 auxb_l[AX_SAMPLES], auxb_r[AX_SAMPLES], auxb_s[AX_SAMPLES];

typedef struct {
    u16 w[118];
    const u8 *aram;
} Voice;

static s16 voice_next_sample(Voice *v) {
    u16 loop_flag = v->w[55], fmt = v->w[56];
    u32 loop_a = ((u32)v->w[57] << 16) | v->w[58];
    u32 end_a  = ((u32)v->w[59] << 16) | v->w[60];
    u32 cur_a  = ((u32)v->w[61] << 16) | v->w[62];
    if (!v->w[7]) return 0;

    s16 sample = 0;
    if (fmt == 0x00) {
        /* GameCube DSP-ADPCM: cur_a is a nibble offset into ARAM. */
        if ((cur_a & 15u) == 0) {
            v->w[80] = v->aram[(cur_a >> 1) & ARAM_MASK];
            cur_a += 2;
        }
        u8 b = v->aram[(cur_a >> 1) & ARAM_MASK];
        s32 nib = (cur_a & 1u) ? (b & 0x0f) : (b >> 4);
        if (nib >= 8) nib -= 16;
        u16 ps = v->w[80];
        s32 scale = 1 << (ps & 0x0f);
        u32 idx = (ps >> 4) & 7u;
        s16 c1 = (s16)v->w[63 + 2 * idx], c2 = (s16)v->w[63 + 2 * idx + 1];
        s16 yn1 = (s16)v->w[81], yn2 = (s16)v->w[82];
        s64 tmp = ((s64)(scale * nib) << 11) + 1024 + (s64)c1 * yn1 + (s64)c2 * yn2;
        sample = clamp16(tmp >> 11);
        v->w[82] = (u16)yn1;
        v->w[81] = (u16)sample;
        cur_a++;
    } else if (fmt == 0x0a) {
        /* 16-bit big-endian PCM: cur_a is a sample index. */
        u32 off = (cur_a * 2u) & (ARAM_MASK & ~1u);
        sample = rds16_be(v->aram + off);
        cur_a++;
    } else if (fmt == 0x19) {
        /* 8-bit signed PCM: cur_a is a byte offset. */
        sample = (s16)((s8)v->aram[cur_a & ARAM_MASK] << 8);
        cur_a++;
    } else {
        v->w[7] = 0;
        return 0;
    }

    if (cur_a > end_a || (fmt == 0x00 && cur_a == end_a && (end_a & 15u) == 0)) {
        if (loop_flag) {
            cur_a = loop_a;
            if (fmt == 0x00 && v->w[8] == 0) {
                v->w[80] = v->w[90];
                v->w[81] = v->w[91];
                v->w[82] = v->w[92];
            }
        } else {
            v->w[7] = 0;
        }
    }
    v->w[61] = (u16)(cur_a >> 16);
    v->w[62] = (u16)(cur_a & 0xffffu);
    return sample;
}

static void process_voice(u32 pb_addr, const u8 *aram) {
    u8 *mem = guest_ptr(pb_addr);
    Voice v;
    v.aram = aram;
    for (int i = 0; i < 118; i++) v.w[i] = rd16_be(mem + 2 * i);
    if (!v.w[7]) return;

    u32 upd_addr = ((u32)v.w[39] << 16) | v.w[40];
    int has_upd = upd_addr >= 0x80000000u && upd_addr < 0x81800000u;

    for (int sf = 0; sf < 5; sf++) {
        u16 nupd = v.w[34 + sf];
        if (has_upd && nupd) {
            for (u16 u = 0; u < nupd; u++) {
                u8 *up = guest_ptr(upd_addr);
                u16 off = rd16_be(up), val = rd16_be(up + 2);
                upd_addr += 4;
                if (off < 118) v.w[off] = val;
            }
        }
        if (!v.w[7]) break;

        u16 src_type = v.w[4], mc = v.w[6];
        u16 vL = v.w[9], vR = v.w[11], vAL = v.w[13], vAR = v.w[15], vBL = v.w[17], vBR = v.w[19];
        u16 vBS = v.w[21], vS = v.w[23], vAS = v.w[25];
        s16 dL = (s16)v.w[10], dR = (s16)v.w[12], dAL = (s16)v.w[14], dAR = (s16)v.w[16];
        s16 dBL = (s16)v.w[18], dBR = (s16)v.w[20], dBS = (s16)v.w[22], dS = (s16)v.w[24], dAS = (s16)v.w[26];
        u16 ve_vol = v.w[50];
        s16 ve_delta = (s16)v.w[51];
        u32 ratio = ((u32)v.w[83] << 16) | v.w[84];
        if (ratio == 0) ratio = 0x10000u;
        if (ratio > 0x40000u) ratio = 0x40000u;
        u32 frac = v.w[85];
        s16 last[4] = { (s16)v.w[86], (s16)v.w[87], (s16)v.w[88], (s16)v.w[89] };
        int base = sf * SUB_SAMPLES;

        for (int i = 0; i < SUB_SAMPLES; i++) {
            u32 step = frac + ratio;
            u32 adv = step >> 16;
            frac = step & 0xffffu;
            while (adv--) {
                last[0] = last[1]; last[1] = last[2]; last[2] = last[3];
                last[3] = v.w[7] ? voice_next_sample(&v) : 0;
            }
            s32 s = src_type == 0 ? (s32)last[3] : (s32)last[2] + (((s32)(last[3] - last[2]) * (s32)frac) >> 16);
            s = (s * (s32)ve_vol) >> 15;
            if (ve_delta) ve_vol = ramp_u16(ve_vol, ve_delta);

            int idx = base + i;
            if (mc & 0x0001u) main_l[idx] += (s * (s32)vL) >> 15;
            if (mc & 0x0002u) main_r[idx] += (s * (s32)vR) >> 15;
            if (mc & 0x0008u) main_s[idx] += (s * (s32)vS) >> 15;
            if (mc & 0x0010u) auxa_l[idx] += (s * (s32)vAL) >> 15;
            if (mc & 0x0020u) auxa_r[idx] += (s * (s32)vAR) >> 15;
            if (mc & 0x0100u) auxa_s[idx] += (s * (s32)vAS) >> 15;
            if (mc & 0x0200u) auxb_l[idx] += (s * (s32)vBL) >> 15;
            if (mc & 0x0400u) auxb_r[idx] += (s * (s32)vBR) >> 15;
            if (mc & 0x1000u) auxb_s[idx] += (s * (s32)vBS) >> 15;

            if (mc & 0x0004u) { vL = ramp_u16(vL, dL); vR = ramp_u16(vR, dR); }
            if (mc & 0x0080u) { vS = ramp_u16(vS, dS); }
            if (mc & 0x0040u) { vAL = ramp_u16(vAL, dAL); vAR = ramp_u16(vAR, dAR); }
            if (mc & 0x4000u) { vAS = ramp_u16(vAS, dAS); }
            if (mc & 0x0800u) { vBL = ramp_u16(vBL, dBL); vBR = ramp_u16(vBR, dBR); }
            if (mc & 0x2000u) { vBS = ramp_u16(vBS, dBS); }
        }

        v.w[9] = vL; v.w[11] = vR; v.w[13] = vAL; v.w[15] = vAR;
        v.w[17] = vBL; v.w[19] = vBR; v.w[21] = vBS; v.w[23] = vS; v.w[25] = vAS;
        v.w[50] = ve_vol;
        v.w[85] = (u16)frac;
        for (int k = 0; k < 4; k++) v.w[86 + k] = (u16)last[k];
    }

    /* Write dynamic playback state back to guest AXPB so the game tracks completion and continuity. */
    wr16_be(mem + 2 * 7, v.w[7]);
    for (int i = 9; i <= 26; i++) wr16_be(mem + 2 * i, v.w[i]);
    wr16_be(mem + 2 * 50, v.w[50]);
    wr16_be(mem + 2 * 61, v.w[61]); wr16_be(mem + 2 * 62, v.w[62]);
    wr16_be(mem + 2 * 80, v.w[80]); wr16_be(mem + 2 * 81, v.w[81]); wr16_be(mem + 2 * 82, v.w[82]);
    for (int i = 85; i <= 89; i++) wr16_be(mem + 2 * i, v.w[i]);
}

static void aux_exchange(u32 out_addr, u32 in_addr, s32 *l, s32 *r, s32 *s, int has_s) {
    if (out_addr) {
        u8 *o = guest_ptr(out_addr);
        for (int i = 0; i < AX_SAMPLES; i++) wr32_be(o + 4 * i, (u32)l[i]);
        for (int i = 0; i < AX_SAMPLES; i++) wr32_be(o + 4 * (AX_SAMPLES + i), (u32)r[i]);
        if (has_s) for (int i = 0; i < AX_SAMPLES; i++) wr32_be(o + 4 * (2 * AX_SAMPLES + i), (u32)s[i]);
    }
    if (in_addr) {
        const u8 *in = guest_ptr(in_addr);
        for (int i = 0; i < AX_SAMPLES; i++) main_l[i] += (s32)rd32_be(in + 4 * i);
        for (int i = 0; i < AX_SAMPLES; i++) main_r[i] += (s32)rd32_be(in + 4 * (AX_SAMPLES + i));
        if (has_s) for (int i = 0; i < AX_SAMPLES; i++) main_s[i] += (s32)rd32_be(in + 4 * (2 * AX_SAMPLES + i));
    }
}

void dsp_run_ax(u32 cl_addr, const u8 *aram) {
    u8 *p = guest_ptr(cl_addr);
    u32 pos = 0, pb_head = 0, master_vol = 0x8000u;

    for (int step = 0; step < 64 && pos < 768; step++) {
        u16 op = rd16_be(p + pos);
        pos += 2;
        if (op == 0x000f) break;
        switch (op) {
        case 0x0000: /* CMD_SETUP */
            pos += 4;
            memset(main_l, 0, sizeof main_l); memset(main_r, 0, sizeof main_r); memset(main_s, 0, sizeof main_s);
            memset(auxa_l, 0, sizeof auxa_l); memset(auxa_r, 0, sizeof auxa_r); memset(auxa_s, 0, sizeof auxa_s);
            memset(auxb_l, 0, sizeof auxb_l); memset(auxb_r, 0, sizeof auxb_r); memset(auxb_s, 0, sizeof auxb_s);
            break;
        case 0x0001: pos += 8; break;
        case 0x0002: /* CMD_PB_ADDR */
            pb_head = ((u32)rd16_be(p + pos) << 16) | rd16_be(p + pos + 2);
            pos += 4;
            break;
        case 0x0003: /* CMD_PROCESS */
            for (u32 pb = pb_head, n = 0; pb && n < 128; n++) {
                u8 *m = guest_ptr(pb);
                u32 nxt = ((u32)rd16_be(m) << 16) | rd16_be(m + 2);
                process_voice(pb, aram);
                pb = nxt;
            }
            break;
        case 0x0004: { /* CMD_MIX_AUXA (L/R) */
            u32 out_a = ((u32)rd16_be(p + pos) << 16) | rd16_be(p + pos + 2);
            u32 in_a  = ((u32)rd16_be(p + pos + 4) << 16) | rd16_be(p + pos + 6);
            pos += 8;
            aux_exchange(out_a, in_a, auxa_l, auxa_r, auxa_s, 0);
            break;
        }
        case 0x0005: { /* CMD_MIX_AUXB (L/R) */
            u32 out_a = ((u32)rd16_be(p + pos) << 16) | rd16_be(p + pos + 2);
            u32 in_a  = ((u32)rd16_be(p + pos + 4) << 16) | rd16_be(p + pos + 6);
            pos += 8;
            aux_exchange(out_a, in_a, auxb_l, auxb_r, auxb_s, 0);
            break;
        }
        case 0x0010: { /* CMD_MIX_AUXB_SURROUND (L/R/S) */
            u32 out_a = ((u32)rd16_be(p + pos) << 16) | rd16_be(p + pos + 2);
            u32 in_a  = ((u32)rd16_be(p + pos + 4) << 16) | rd16_be(p + pos + 6);
            pos += 8;
            aux_exchange(out_a, in_a, auxb_l, auxb_r, auxb_s, 1);
            break;
        }
        case 0x0013: { /* CMD_MIX_AUXA_SURROUND (6 separate L/R/S out + in buffers) */
            u32 a[6];
            for (int k = 0; k < 6; k++) a[k] = ((u32)rd16_be(p + pos + 4 * k) << 16) | rd16_be(p + pos + 4 * k + 2);
            pos += 24;
            s32 *ch[3] = { auxa_l, auxa_r, auxa_s }, *mc[3] = { main_l, main_r, main_s };
            for (int k = 0; k < 3; k++) {
                if (a[k]) { u8 *o = guest_ptr(a[k]); for (int i = 0; i < AX_SAMPLES; i++) wr32_be(o + 4 * i, (u32)ch[k][i]); }
                if (a[3 + k]) { const u8 *in = guest_ptr(a[3 + k]); for (int i = 0; i < AX_SAMPLES; i++) mc[k][i] += (s32)rd32_be(in + 4 * i); }
            }
            break;
        }
        case 0x0007: case 0x000a: case 0x0011: pos += 4; break;
        case 0x0012: /* CMD_MASTER_VOLUME */
            master_vol = rd16_be(p + pos);
            pos += 2;
            break;
        case 0x000e: { /* CMD_OUTPUT */
            u32 dst = ((u32)rd16_be(p + pos + 4) << 16) | rd16_be(p + pos + 6);
            pos += 8;
            if (!dst) break;
            u8 *o = guest_ptr(dst);
            for (int i = 0; i < AX_SAMPLES; i++) {
                s64 l = ((s64)(main_l[i] + (main_s[i] >> 1)) * (s64)master_vol) >> 15;
                s64 r = ((s64)(main_r[i] + (main_s[i] >> 1)) * (s64)master_vol) >> 15;
                wr16_be(o + 4 * i, (u16)clamp16(l));
                wr16_be(o + 4 * i + 2, (u16)clamp16(r));
            }
            break;
        }
        default:
            return;
        }
    }
}

/* ---- AI DMA -> stereo ring buffer + optional WAV capture ---- */
static void wav_open_if_needed(void) {
    static int checked;
    if (checked) return;
    checked = 1;
    const char *path = getenv("NF_WAV");
    if (!path || !*path) return;
    wav_fp = fopen(path, "wb");
    if (!wav_fp) return;
    u8 hdr[44] = { 'R','I','F','F', 0,0,0,0, 'W','A','V','E', 'f','m','t',' ', 16,0,0,0, 1,0, 2,0,
                   0x00,0x7d,0x00,0x00, 0x00,0xf4,0x01,0x00, 4,0, 16,0, 'd','a','t','a', 0,0,0,0 };
    fwrite(hdr, 1, 44, wav_fp);
}

void audio_close(void) {
    if (!wav_fp) return;
    u32 riff = 36 + wav_bytes;
    fseek(wav_fp, 4, SEEK_SET); fwrite(&riff, 4, 1, wav_fp);
    fseek(wav_fp, 40, SEEK_SET); fwrite(&wav_bytes, 4, 1, wav_fp);
    fclose(wav_fp);
    wav_fp = 0;
}

void audio_dma(const u8 *src_be, u32 bytes) {
    u32 frames = bytes / 4;
    if (!frames) return;
    wav_open_if_needed();
    g_audio_blocks++;

    u32 w = atomic_load_explicit(&ring_w, memory_order_relaxed);
    u32 r = atomic_load_explicit(&ring_r, memory_order_acquire);
    u32 used = w - r;
    if (used + frames >= RING_FRAMES) {
        /* Drop oldest queued frames if game runs faster than real-time (e.g., headless tests). */
        atomic_store_explicit(&ring_r, w + frames - RING_FRAMES + 160, memory_order_release);
    }

    s16 tmp[512];
    for (u32 i = 0; i < frames; i++) {
        s16 l = rds16_be(src_be + 4 * i), rr = rds16_be(src_be + 4 * i + 2);
        u32 al = (u32)(l < 0 ? -(int)l : (int)l), ar = (u32)(rr < 0 ? -(int)rr : (int)rr);
        if (al > g_audio_peak) g_audio_peak = al;
        if (ar > g_audio_peak) g_audio_peak = ar;
        u32 idx = (w + i) & RING_MASK;
        ring[2 * idx] = l;
        ring[2 * idx + 1] = rr;
        if (wav_fp && i < 256) { tmp[2 * i] = l; tmp[2 * i + 1] = rr; }
    }
    atomic_store_explicit(&ring_w, w + frames, memory_order_release);
    if (wav_fp) {
        u32 n = frames < 256 ? frames : 256;
        fwrite(tmp, 4, n, wav_fp);
        wav_bytes += n * 4;
    }
}

u32 audio_pull(s16 *out_stereo, u32 frames) {
    u32 r = atomic_load_explicit(&ring_r, memory_order_relaxed);
    u32 w = atomic_load_explicit(&ring_w, memory_order_acquire);
    u32 avail = w - r;
    if (avail > RING_FRAMES) { r = w; avail = 0; }
    u32 take = frames < avail ? frames : avail;
    for (u32 i = 0; i < take; i++) {
        u32 idx = (r + i) & RING_MASK;
        out_stereo[2 * i] = ring[2 * idx];
        out_stereo[2 * i + 1] = ring[2 * idx + 1];
    }
    if (take < frames) memset(out_stereo + 2 * take, 0, (size_t)(frames - take) * 4);
    atomic_store_explicit(&ring_r, r + take, memory_order_release);
    return take;
}
