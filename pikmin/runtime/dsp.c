/* GameCube AX DSP high-level mixer and lock-free stereo output ring buffer.
   Processes the game's standard AX command lists (160 samples = 5 ms at 32 kHz),
   decodes DSP-ADPCM / PCM16 / PCM8 from ARAM, mixes dry + AuxA/AuxB reverb busses,
   and feeds audio_pull() for SDL3 (Mac) and AAudio (Quest). */
#include "host.h"
#include <stdatomic.h>

#define AX_SAMPLES 160
#define SUB_SAMPLES 32
#define ARAM_MASK ((16u << 20) - 1u)

/* Lock-free stereo S16 ring buffer (~512 ms capacity at 32 kHz for smooth jitter absorption). */
#define RING_FRAMES 16384u
#define RING_MASK (RING_FRAMES - 1u)
static s16 ring[RING_FRAMES * 2];
static atomic_uint ring_r, ring_w;

u64 g_audio_blocks;
u32 g_audio_peak;
u32 g_sfx_peak;
u32 g_dtk_peak;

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
            if (fmt == 0x00) {
                v->w[80] = v->w[90];
                if (v->w[8] == 0) {
                    v->w[81] = v->w[91];
                    v->w[82] = v->w[92];
                }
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

/* ---- MusyX v1 (Factor 5) DSP high-level mixer ---- */
static void process_voice_musyx(u32 pb_addr, const u8 *aram) {
    u8 *mem = guest_ptr(pb_addr);
    Voice v;
    v.aram = aram;
    memset(v.w, 0, sizeof v.w);
    for (int i = 0; i < 93; i++) v.w[i] = rd16_be(mem + 2 * i);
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
                if (off < 93) v.w[off] = val;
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
        u32 ratio = (src_type == 2) ? 0x10000u : (((u32)v.w[83] << 16) | v.w[84]);
        if (ratio == 0) ratio = 0x10000u;
        if (ratio > 0x40000u) ratio = 0x40000u;
        u32 frac = v.w[85];
        s16 last[4] = { (s16)v.w[86], (s16)v.w[87], (s16)v.w[88], (s16)v.w[89] };
        int base = sf * SUB_SAMPLES;
        int ramp = (mc & 0x0008u) != 0;
        int auxa = (mc & 0x0001u) != 0;
        int auxb = (mc & 0x0002u) != 0;
        int surr = (mc & 0x0004u) != 0;

        for (int i = 0; i < SUB_SAMPLES; i++) {
            u32 step = frac + ratio;
            u32 adv = step >> 16;
            frac = step & 0xffffu;
            while (adv--) {
                last[0] = last[1]; last[1] = last[2]; last[2] = last[3];
                last[3] = v.w[7] ? voice_next_sample(&v) : 0;
            }
            s32 s = (src_type == 2) ? (s32)last[3] : (s32)last[2] + (((s32)(last[3] - last[2]) * (s32)frac) >> 16);
            s = (s * (s32)ve_vol) >> 15;
            if (ve_delta) ve_vol = ramp_u16(ve_vol, ve_delta);

            int idx = base + i;
            main_l[idx] += (s * (s32)vL) >> 15;
            main_r[idx] += (s * (s32)vR) >> 15;
            if (surr) main_s[idx] += (s * (s32)vS) >> 15;
            if (auxa) {
                auxa_l[idx] += (s * (s32)vAL) >> 15;
                auxa_r[idx] += (s * (s32)vAR) >> 15;
                if (surr) auxa_s[idx] += (s * (s32)vAS) >> 15;
            }
            if (auxb) {
                auxb_l[idx] += (s * (s32)vBL) >> 15;
                auxb_r[idx] += (s * (s32)vBR) >> 15;
                if (surr) auxb_s[idx] += (s * (s32)vBS) >> 15;
            }
            if (ramp) {
                vL = ramp_u16(vL, dL); vR = ramp_u16(vR, dR);
                if (surr) vS = ramp_u16(vS, dS);
                if (auxa) { vAL = ramp_u16(vAL, dAL); vAR = ramp_u16(vAR, dAR); if (surr) vAS = ramp_u16(vAS, dAS); }
                if (auxb) { vBL = ramp_u16(vBL, dBL); vBR = ramp_u16(vBR, dBR); if (surr) vBS = ramp_u16(vBS, dBS); }
            }
        }

        v.w[9] = vL; v.w[11] = vR; v.w[13] = vAL; v.w[15] = vAR;
        v.w[17] = vBL; v.w[19] = vBR; v.w[21] = vBS; v.w[23] = vS; v.w[25] = vAS;
        v.w[50] = ve_vol;
        v.w[85] = (u16)frac;
        for (int k = 0; k < 4; k++) v.w[86 + k] = (u16)last[k];
    }

    wr16_be(mem + 2 * 7, v.w[7]);
    for (int i = 9; i <= 26; i++) wr16_be(mem + 2 * i, v.w[i]);
    wr16_be(mem + 2 * 50, v.w[50]);
    wr16_be(mem + 2 * 61, v.w[61]); wr16_be(mem + 2 * 62, v.w[62]);
    wr16_be(mem + 2 * 80, v.w[80]); wr16_be(mem + 2 * 81, v.w[81]); wr16_be(mem + 2 * 82, v.w[82]);
    for (int i = 85; i <= 89; i++) wr16_be(mem + 2 * i, v.w[i]);
}

void dsp_run_musyx(u32 cl_addr, const u8 *aram) {
    u8 *p = guest_ptr(cl_addr);
    u32 pos = 0, pb_head = 0;

    for (int step = 0; step < 512 && pos < 1024; step++) {
        u16 op = rd16_be(p + pos);
        pos += 2;
        if (op == 0x000f) break;
        switch (op) {
        case 0x0000: /* CMD_SETUP (studio) */
            pos += 4;
            memset(main_l, 0, sizeof main_l); memset(main_r, 0, sizeof main_r); memset(main_s, 0, sizeof main_s);
            memset(auxa_l, 0, sizeof auxa_l); memset(auxa_r, 0, sizeof auxa_r); memset(auxa_s, 0, sizeof auxa_s);
            memset(auxb_l, 0, sizeof auxb_l); memset(auxb_r, 0, sizeof auxb_r); memset(auxb_s, 0, sizeof auxb_s);
            break;
        case 0x0001: { /* CMD_ADD_STUDIO_VOL */
            u32 src = ((u32)rd16_be(p + pos) << 16) | rd16_be(p + pos + 2);
            u16 vL = rd16_be(p + pos + 4), vR = rd16_be(p + pos + 6), vS = rd16_be(p + pos + 8);
            pos += 10;
            if (src) {
                const u8 *in = guest_ptr(src);
                for (int i = 0; i < AX_SAMPLES; i++) {
                    main_l[i] += (s32)(((s64)(s32)rd32_be(in + 4 * i) * vL) >> 15);
                    main_r[i] += (s32)(((s64)(s32)rd32_be(in + 4 * (AX_SAMPLES + i)) * vR) >> 15);
                    main_s[i] += (s32)(((s64)(s32)rd32_be(in + 4 * (2 * AX_SAMPLES + i)) * vS) >> 15);
                }
            }
            break;
        }
        case 0x0002: /* CMD_PB_ADDR */
            pb_head = ((u32)rd16_be(p + pos) << 16) | rd16_be(p + pos + 2);
            pos += 4;
            break;
        case 0x0003: /* CMD_PROCESS */
            for (u32 pb = pb_head, n = 0; pb && n < 128; n++) {
                u8 *m = guest_ptr(pb);
                u32 nxt = ((u32)rd16_be(m) << 16) | rd16_be(m + 2);
                process_voice_musyx(pb, aram);
                pb = nxt;
            }
            break;
        case 0x0004: { /* CMD_MIX_AUXA (L/R/S) */
            u32 out_a = ((u32)rd16_be(p + pos) << 16) | rd16_be(p + pos + 2);
            u32 in_a  = ((u32)rd16_be(p + pos + 4) << 16) | rd16_be(p + pos + 6);
            pos += 8;
            aux_exchange(out_a, in_a, auxa_l, auxa_r, auxa_s, 1);
            break;
        }
        case 0x0005: /* CMD_MIX_AUXB (L/R/S) */
        case 0x0010: { /* CMD_MIX_AUXB_DPL2 */
            u32 out_a = ((u32)rd16_be(p + pos) << 16) | rd16_be(p + pos + 2);
            u32 in_a  = ((u32)rd16_be(p + pos + 4) << 16) | rd16_be(p + pos + 6);
            pos += 8;
            aux_exchange(out_a, in_a, auxb_l, auxb_r, auxb_s, 1);
            break;
        }
        case 0x0006: { /* CMD_SAVE_STUDIO */
            u32 dst = ((u32)rd16_be(p + pos) << 16) | rd16_be(p + pos + 2);
            pos += 4;
            if (dst) {
                u8 *o = guest_ptr(dst);
                for (int i = 0; i < AX_SAMPLES; i++) wr32_be(o + 4 * i, (u32)main_l[i]);
                for (int i = 0; i < AX_SAMPLES; i++) wr32_be(o + 4 * (AX_SAMPLES + i), (u32)main_r[i]);
                for (int i = 0; i < AX_SAMPLES; i++) wr32_be(o + 4 * (2 * AX_SAMPLES + i), (u32)main_s[i]);
            }
            break;
        }
        case 0x0009: { /* CMD_MIX_STUDIO (into final mix) */
            u32 src = ((u32)rd16_be(p + pos) << 16) | rd16_be(p + pos + 2);
            pos += 4;
            if (src) {
                const u8 *in = guest_ptr(src);
                for (int i = 0; i < AX_SAMPLES; i++) main_l[i] += (s32)rd32_be(in + 4 * i);
                for (int i = 0; i < AX_SAMPLES; i++) main_r[i] += (s32)rd32_be(in + 4 * (AX_SAMPLES + i));
                for (int i = 0; i < AX_SAMPLES; i++) main_s[i] += (s32)rd32_be(in + 4 * (2 * AX_SAMPLES + i));
            }
            break;
        }
        case 0x000d: { /* CMD_MORE (chain to next 384-byte command list chunk) */
            u32 next_a = ((u32)rd16_be(p + pos) << 16) | rd16_be(p + pos + 2);
            if (!next_a) return;
            p = guest_ptr(next_a);
            pos = 0;
            break;
        }
        case 0x0011: /* CMD_FINAL_INIT */
            pos += 4;
            memset(main_l, 0, sizeof main_l); memset(main_r, 0, sizeof main_r); memset(main_s, 0, sizeof main_s);
            break;
        case 0x000e: { /* CMD_OUTPUT */
            u32 dst = ((u32)rd16_be(p + pos + 4) << 16) | rd16_be(p + pos + 6);
            pos += 8;
            if (!dst) break;
            u8 *o = guest_ptr(dst);
            for (int i = 0; i < AX_SAMPLES; i++) {
                s16 l = clamp16((s64)main_l[i] + ((s64)main_s[i] >> 1));
                s16 r = clamp16((s64)main_r[i] + ((s64)main_s[i] >> 1));
                u32 al = (u32)(l < 0 ? -(int)l : (int)l), ar = (u32)(r < 0 ? -(int)r : (int)r);
                if (al > g_sfx_peak) g_sfx_peak = al;
                if (ar > g_sfx_peak) g_sfx_peak = ar;
                wr16_be(o + 4 * i, (u16)l);
                wr16_be(o + 4 * i + 2, (u16)r);
            }
            break;
        }
        default:
            if (g_verbose) printf("[musyx unknown op %04x at pos %u]\n", op, pos - 2);
            return;
        }
    }
}

/* ---- GameCube DTK (DVD Audio Stream) 48 kHz Stereo ADPCM Decoder ---- */
static struct {
    int playing;        /* DI stream active */
    int stop_at_end;    /* DI 0xE1/00 off=0 len=0: stop instead of looping at end */
    int ai_play;        /* AI AICR bit 0 */
    int ai_48k;         /* AI AICR bit 1 */
    u8 vol_l, vol_r;    /* AI AIVR L/R (0..255) */
    u64 start, cur, end;
    u32 length;
    s32 yn1_l, yn2_l, yn1_r, yn2_r;
    u8 buf[4096];       /* 128 ADPCM blocks = 3584 stereo samples */
    u32 buf_pos, buf_len;
    s16 pcm[28 * 2];    /* decoded current 32-byte block */
    u32 pcm_idx;        /* 0..28 */
} dtk;

void dtk_stream_start(u64 byte_off, u32 len) {
    dtk.start = byte_off & ~31ull;
    dtk.length = len & ~31u;
    dtk.cur = dtk.start;
    dtk.end = dtk.start + dtk.length;
    dtk.yn1_l = dtk.yn2_l = dtk.yn1_r = dtk.yn2_r = 0;
    dtk.buf_pos = dtk.buf_len = 0;
    dtk.pcm_idx = 28;
    dtk.stop_at_end = 0;
    dtk.playing = dtk.length >= 32;
    if (g_verbose) printf("[dtk start off=%llx len=%u]\n", (unsigned long long)dtk.start, dtk.length);
}

void dtk_stream_stop_at_end(void) {
    dtk.stop_at_end = 1;
}

void dtk_stream_stop(void) {
    dtk.playing = 0;
    dtk.stop_at_end = 0;
    dtk.buf_pos = dtk.buf_len = 0;
    dtk.pcm_idx = 28;
}

u32 dtk_stream_status(u32 sub) {
    u64 play_pos = dtk.cur - (u64)(dtk.buf_len - dtk.buf_pos);
    switch (sub) {
    case 0: return dtk.playing ? 1u : 0u;
    case 1: return (u32)(play_pos >> 2);
    case 2: return (u32)(dtk.start >> 2);
    case 3: return dtk.length;
    default: return 0;
    }
}

void dtk_set_ai(int playing, int rate_48k, u8 vol_l, u8 vol_r) {
    dtk.ai_play = playing;
    dtk.ai_48k = rate_48k;
    dtk.vol_l = vol_l;
    dtk.vol_r = vol_r;
}

static s16 dtk_sample(int nib, u8 hdr, s32 *yn1, s32 *yn2) {
    static const s32 c1t[4] = { 0, 60, 115, 98 };
    static const s32 c2t[4] = { 0, 0, -52, -55 };
    int s = hdr & 0x0f;
    int ci = (hdr >> 4) & 0x0f;
    if (ci > 3) ci = 0;
    s32 delta = (s <= 12) ? ((s32)nib << (12 - s)) : ((s32)nib >> (s - 12));
    s32 pred = (*yn1 * c1t[ci] + *yn2 * c2t[ci] + 32) >> 6;
    s16 val = clamp16((s64)delta + (s64)pred);
    *yn2 = *yn1;
    *yn1 = val;
    return val;
}

static void dtk_next_stereo(s16 *out_l, s16 *out_r) {
    if (dtk.pcm_idx >= 28) {
        if (dtk.buf_pos + 32 > dtk.buf_len) {
            if (dtk.cur >= dtk.end) {
                if (dtk.stop_at_end) {
                    dtk.playing = 0;
                    *out_l = *out_r = 0;
                    return;
                }
                dtk.cur = dtk.start;
                dtk.yn1_l = dtk.yn2_l = dtk.yn1_r = dtk.yn2_r = 0;
            }
            u64 rem = dtk.end - dtk.cur;
            u32 chunk = rem > sizeof dtk.buf ? (u32)sizeof dtk.buf : (u32)(rem & ~31ull);
            if (chunk < 32) { *out_l = *out_r = 0; return; }
            disc_read_bytes(dtk.cur, chunk, dtk.buf);
            dtk.cur += chunk;
            dtk.buf_pos = 0;
            dtk.buf_len = chunk;
        }
        const u8 *b = dtk.buf + dtk.buf_pos;
        dtk.buf_pos += 32;
        u8 hl = b[0], hr = b[1];
        for (int i = 0; i < 28; i++) {
            u8 byte = b[4 + i];
            int nl = (s8)(byte << 4) >> 4;
            int nr = (s8)byte >> 4;
            dtk.pcm[2 * i]     = dtk_sample(nl, hl, &dtk.yn1_l, &dtk.yn2_l);
            dtk.pcm[2 * i + 1] = dtk_sample(nr, hr, &dtk.yn1_r, &dtk.yn2_r);
        }
        dtk.pcm_idx = 0;
    }
    *out_l = dtk.pcm[2 * dtk.pcm_idx];
    *out_r = dtk.pcm[2 * dtk.pcm_idx + 1];
    dtk.pcm_idx++;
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

    s16 dtk_l[512], dtk_r[512];
    int mix_dtk = dtk.playing && dtk.ai_play;
    if (mix_dtk && frames <= 512) {
        if (dtk.ai_48k) {
            /* Exact 3:2 resample (48 kHz DTK -> 32 kHz AI output): 3 input frames per 2 output frames. */
            for (u32 i = 0; i < frames; i += 2) {
                s16 l0, r0, l1, r1, l2, r2;
                dtk_next_stereo(&l0, &r0);
                dtk_next_stereo(&l1, &r1);
                dtk_next_stereo(&l2, &r2);
                dtk_l[i] = l0;
                dtk_r[i] = r0;
                if (i + 1 < frames) {
                    dtk_l[i + 1] = (s16)(((s32)l1 + (s32)l2) >> 1);
                    dtk_r[i + 1] = (s16)(((s32)r1 + (s32)r2) >> 1);
                }
            }
        } else {
            for (u32 i = 0; i < frames; i++) dtk_next_stereo(&dtk_l[i], &dtk_r[i]);
        }
    } else {
        mix_dtk = 0;
    }

    s16 tmp[512];
    for (u32 i = 0; i < frames; i++) {
        s32 l = rds16_be(src_be + 4 * i), rr = rds16_be(src_be + 4 * i + 2);
        if (mix_dtk) {
            s32 ml = ((s32)dtk_l[i] * (s32)dtk.vol_l) / 255;
            s32 mr = ((s32)dtk_r[i] * (s32)dtk.vol_r) / 255;
            u32 aml = (u32)(ml < 0 ? -ml : ml), amr = (u32)(mr < 0 ? -mr : mr);
            if (aml > g_dtk_peak) g_dtk_peak = aml;
            if (amr > g_dtk_peak) g_dtk_peak = amr;
            l += ml;
            rr += mr;
        }
        s16 sl = clamp16(l), sr = clamp16(rr);
        u32 al = (u32)(sl < 0 ? -(int)sl : (int)sl), ar = (u32)(sr < 0 ? -(int)sr : (int)sr);
        if (al > g_audio_peak) g_audio_peak = al;
        if (ar > g_audio_peak) g_audio_peak = ar;
        if (al > g_sfx_peak) g_sfx_peak = al;
        if (ar > g_sfx_peak) g_sfx_peak = ar;
        u32 idx = (w + i) & RING_MASK;
        ring[2 * idx] = sl;
        ring[2 * idx + 1] = sr;
        if (wav_fp && i < 256) { tmp[2 * i] = sl; tmp[2 * i + 1] = sr; }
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

/* ---- JAudio v1 (Luigi's Mansion / Jac_DSP) 64-voice AFC/PCM mixer ---- */
typedef struct {
    u32 cur_sample;
    u32 frac;       /* 12-bit fixed-point phase (0..4095) */
    s16 yn1, yn2;
    s16 blk[16];
    u32 blk_no;     /* ~0u = invalid */
    u32 last_addr;
} JaVoice;

static JaVoice ja_v[64];
static s32 ja_mix_l[640], ja_mix_r[640];

static void ja_decode_afc(JaVoice *jv, u32 aram_addr, u32 blk_no, int is_2bit, const s16 coef[32], const u8 *aram) {
    u32 bsize = is_2bit ? 5u : 9u;
    u32 off = (aram_addr + blk_no * bsize) & ARAM_MASK;
    u8 hdr = aram[off];
    s32 scale = 1 << ((hdr >> 4) & 0x0f);
    u32 idx = hdr & 0x0f;
    s32 c1 = coef[2 * idx], c2 = coef[2 * idx + 1];
    s32 yn1 = jv->yn1, yn2 = jv->yn2;
    if (!is_2bit) {
        for (int i = 0; i < 16; i++) {
            u8 b = aram[(off + 1 + (u32)(i >> 1)) & ARAM_MASK];
            s32 nib = (i & 1) ? (b & 0x0f) : (b >> 4);
            if (nib >= 8) nib -= 16;
            s32 s = clamp16(((((s64)nib * scale) << 11) + 1024 + (s64)yn1 * c1 + (s64)yn2 * c2) >> 11);
            jv->blk[i] = (s16)s;
            yn2 = yn1; yn1 = s;
        }
    } else {
        for (int i = 0; i < 16; i++) {
            u8 b = aram[(off + 1 + (u32)(i >> 2)) & ARAM_MASK];
            s32 nib = (b >> (6 - 2 * (i & 3))) & 3;
            if (nib >= 2) nib -= 4;
            s32 s = clamp16(((((s64)nib * scale) << 13) + 1024 + (s64)yn1 * c1 + (s64)yn2 * c2) >> 11);
            jv->blk[i] = (s16)s;
            yn2 = yn1; yn1 = s;
        }
    }
    jv->yn1 = (s16)yn1;
    jv->yn2 = (s16)yn2;
    jv->blk_no = blk_no;
}

static s16 ja_sample(JaVoice *jv, u32 type, u32 aram_addr, u32 pos, u32 ring_len, const s16 coef[32], const u8 *aram) {
    if (type == 9 || type == 5) {
        u32 blk_no = pos >> 4;
        if (jv->blk_no != blk_no || jv->last_addr != aram_addr) {
            if (blk_no == 0 || jv->last_addr != aram_addr) { jv->yn1 = jv->yn2 = 0; }
            jv->last_addr = aram_addr;
            ja_decode_afc(jv, aram_addr, blk_no, type == 5, coef, aram);
        }
        return jv->blk[pos & 15];
    }
    if (type == 33) {
        /* Main-RAM 16-bit PCM stream ring buffer: ring_len = end_pos >> 16. */
        u32 p = ring_len ? (pos % ring_len) : (pos & 0x7fffu);
        return rds16_be(guest_ptr(aram_addr + p * 2u));
    }
    if (type == 16) {
        return rds16_be(aram + ((aram_addr + pos * 2u) & (ARAM_MASK & ~1u)));
    }
    if (type == 8) {
        return (s16)((s8)aram[(aram_addr + pos) & ARAM_MASK] << 8);
    }
    return 0;
}

void dsp_run_jaudio(u32 pb_addr, u32 nvoices, u32 coef_addr, u32 subframes, u32 master_vol, u32 dst_l, u32 dst_r, const u8 *aram) {
    if (!pb_addr || !dst_l || !dst_r || !subframes) return;
    u32 n = subframes * 80u;
    if (n > 640u) n = 640u;
    if (nvoices > 64u) nvoices = 64u;

    s16 coef[32];
    const u8 *cp = coef_addr ? guest_ptr(coef_addr) : 0;
    for (int i = 0; i < 32; i++) coef[i] = cp ? rds16_be(cp + 2 * i) : 0;

    memset(ja_mix_l, 0, n * sizeof(s32));
    memset(ja_mix_r, 0, n * sizeof(s32));

    for (u32 v = 0; v < nvoices; v++) {
        u8 *pb = guest_ptr(pb_addr + v * 384u);
        if (rd16_be(pb + 0) == 0) continue;     /* inactive */
        if (rd16_be(pb + 12) != 0) continue;    /* paused */

        u32 type = rd16_be(pb + 256);
        if (type != 9 && type != 5 && type != 8 && type != 16 && type != 33) continue;

        u32 pitch = rd16_be(pb + 4);
        u32 init = rd16_be(pb + 8);
        u32 loop = rd16_be(pb + 258);
        u32 loop_start = rd32_be(pb + 272);
        u32 end_pos = rd32_be(pb + 276);
        u32 aram_addr = rd32_be(pb + 280);
        if (end_pos == 0) { wr16_be(pb + 0, 0); continue; }

        JaVoice *jv = &ja_v[v];
        if (init) {
            jv->cur_sample = 0;
            jv->frac = 0;
            jv->yn1 = 0;
            jv->yn2 = 0;
            jv->blk_no = ~0u;
            jv->last_addr = aram_addr;
            wr16_be(pb + 8, 0);
        }

        s32 gain_l0 = 0, gain_r0 = 0, gain_l1 = 0, gain_r1 = 0;
        for (int m = 0; m < 6; m++) {
            u8 *mp = pb + 16 + 8 * m;
            u16 bus = rd16_be(mp + 0);
            u16 target = rd16_be(mp + 2);
            u16 cur = rd16_be(mp + 4);
            if (bus == 3328 || bus == 3520 || bus == 3712) { gain_l0 += cur; gain_l1 += target; }
            else if (bus == 3424 || bus == 3616 || bus == 3808) { gain_r0 += cur; gain_r1 += target; }
            if (cur != target) wr16_be(mp + 4, target);
        }
        if (gain_l0 > 32767) gain_l0 = 32767;
        if (gain_r0 > 32767) gain_r0 = 32767;
        if (gain_l1 > 32767) gain_l1 = 32767;
        if (gain_r1 > 32767) gain_r1 = 32767;

        u32 ring_len = (type == 33) ? (end_pos >> 16) : 0;
        int finished = 0;
        for (u32 i = 0; i < n; i++) {
            if (type == 33) {
                if (ring_len && jv->cur_sample >= ring_len) jv->cur_sample %= ring_len;
            } else if (jv->cur_sample >= end_pos) {
                if (loop && loop_start < end_pos) {
                    jv->cur_sample = loop_start;
                    jv->yn1 = rds16_be(pb + 260);
                    jv->yn2 = rds16_be(pb + 262);
                    jv->blk_no = ~0u;
                } else {
                    finished = 1;
                    break;
                }
            }
            s32 s0 = ja_sample(jv, type, aram_addr, jv->cur_sample, ring_len, coef, aram);
            u32 next_pos = jv->cur_sample + 1;
            if (type == 33) { if (ring_len && next_pos >= ring_len) next_pos = 0; }
            else if (next_pos >= end_pos) next_pos = (loop && loop_start < end_pos) ? loop_start : jv->cur_sample;
            s32 s1 = (type == 33 || (next_pos >> 4) == (jv->cur_sample >> 4)) ? ja_sample(jv, type, aram_addr, next_pos, ring_len, coef, aram) : s0;
            s32 s = s0 + (((s1 - s0) * (s32)jv->frac) >> 12);
            s32 gl = gain_l0 + (s32)(((s64)(gain_l1 - gain_l0) * (s64)i) / (s64)n);
            s32 gr = gain_r0 + (s32)(((s64)(gain_r1 - gain_r0) * (s64)i) / (s64)n);
            ja_mix_l[i] += (s * gl) >> 15;
            ja_mix_r[i] += (s * gr) >> 15;

            jv->frac += pitch;
            jv->cur_sample += jv->frac >> 12;
            jv->frac &= 0x0fffu;
        }

        wr32_be(pb + 268, jv->cur_sample);
        if (finished) wr16_be(pb + 0, 0);
    }

    u8 *out_l = guest_ptr(dst_l), *out_r = guest_ptr(dst_r);
    /* JAudio master_vol uses 0x2000 (8192) as 1.0x unity gain -> shift >> 13, with DC-blocking HPF. */
    static float dc_xl, dc_yl, dc_xr, dc_yr;
    s32 mv = master_vol ? (s32)master_vol : 8192;
    for (u32 i = 0; i < n; i++) {
        float xl = (float)(((s64)ja_mix_l[i] * mv) >> 13);
        float xr = (float)(((s64)ja_mix_r[i] * mv) >> 13);
        float yl = xl - dc_xl + 0.995f * dc_yl; dc_xl = xl; dc_yl = yl;
        float yr = xr - dc_xr + 0.995f * dc_yr; dc_xr = xr; dc_yr = yr;
        s16 l = clamp16((s64)yl);
        s16 r = clamp16((s64)yr);
        wr16_be(out_l + 2 * i, (u16)l);
        wr16_be(out_r + 2 * i, (u16)r);
    }
}
