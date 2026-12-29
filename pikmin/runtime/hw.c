/* Minimal GameCube hardware: enough behaviour for the SDK libraries to run. */
#include "host.h"

u64 g_time = TICKS_PER_SEC;
int g_verbose;
int g_di_busy;
static u32 pi_cause, pi_mask, pi_fifo[3];
static u16 vi[64], dsp[32];
static u32 di[10], si[64], exi[3][5], ai[4];
static u8 aram[16 << 20];
static u32 frame;

static u32 be_get(const u16 *r, u32 i) { return (u32)r[i] << 16 | r[i + 1]; }

void pi_set(int bit, int on) { if (on) pi_cause |= 1u << bit; else pi_cause &= ~(1u << bit); }
int pi_pending(void) { return (pi_cause & pi_mask) != 0; }

/* ---- time and video ---- */
#define LINE_TICKS 2574ull
#define LINES 525u
static u64 last_line;
static u64 dec_deadline, di_deadline, mc_irq_deadline, ja_irq_deadline;

static void si_poll_pads(void);
static void ai_dma_tick(void);
static void ai_stream_tick(void);
static void di_tick(void);
static void mc_tick(void);
static void ja_tick(void);
static void cp_drain(void);
static void cp_fire_bp(void);

static void vi_update(void) {
    int on = 0;
    for (int i = 0; i < 4; i++) { u32 v = be_get(vi, 0x18 + 2 * (u32)i); on |= (v >> 31) & (v >> 28 & 1); }
    pi_set(INT_VI, on);
}

static void vi_line(u64 line) {
    u32 v = (u32)(line % LINES) + 1;
    for (u32 i = 0; i < 4; i++) {
        u32 r = 0x18 + 2 * i;
        if ((vi[r] & 0x7ff) == v) vi[r] |= 0x8000;
    }
    vi_update();
    if (v == 1 || v == 263) {
        gx_frame(++frame, be_get(vi, v == 1 ? 0x0e : 0x12));
        si_poll_pads();
        cp_fire_bp();
    }
}

void hw_tick(void) {
    g_time += 40;
    u64 line = g_time / LINE_TICKS;
    while (last_line < line) vi_line(++last_line);
    ai_dma_tick();
    ai_stream_tick();
    di_tick();
    mc_tick();
    ja_tick();
    cp_drain();
    if (dec_deadline && g_time >= dec_deadline) { dec_deadline = 0; g_cpu->irq |= 1; }
}

u64 guest_timebase(void) {
    static u32 last_dec;
    g_time += 8;
    if (g_cpu->dec != last_dec) { last_dec = g_cpu->dec; dec_deadline = (last_dec & 0x80000000u) ? 0 : g_time + last_dec; }
    return g_time;
}

static u32 vi_read(u32 a) {
    u32 i = (a & 0xff) >> 1;
    if (i == 0x16) return (u32)(last_line % LINES) + 1;
    if (i == 0x17) return 1 + (u32)(g_time % LINE_TICKS) * 858 / (u32)LINE_TICKS;
    return i < 64 ? vi[i] : 0;
}
static void vi_write(u32 a, u32 v) {
    u32 i = (a & 0xff) >> 1;
    if (i < 64) vi[i] = (u16)v;
    vi_update();
}

/* ---- disc drive ---- */
static u32 di_imm_res;
static void di_update(void) { u32 s = di[0]; pi_set(INT_DI, ((s >> 1 & 1) & (s >> 2 & 1)) | ((s >> 3 & 1) & (s >> 4 & 1)) | ((s >> 5 & 1) & (s >> 6 & 1))); }
static void di_start(void) {
    u32 cmd = di[2] >> 24, sub = (di[2] >> 16) & 0xff, off = di[3], len = di[4];
    u8 *dst = g_mem + (0x80000000u | (di[5] & 0x3ffffff));
    di_imm_res = 0;
    if (g_verbose) printf("[disc %02x/%02x offset %llx length %x to %08x]\n", cmd, sub, (unsigned long long)off << 2, len, di[5]);
    if (cmd == 0xa8) disc_read(off, len, dst);
    else if (cmd == 0x12) { memset(dst, 0, 32); memcpy(dst + 4, "\x20\x01\x06\x08", 4); }
    else if (cmd == 0xe1) {
        if (sub == 0x00) {
            if (off || len) dtk_stream_start((u64)off << 2, len);
            else dtk_stream_stop_at_end();
        } else {
            dtk_stream_stop();
        }
    } else if (cmd == 0xe2) {
        di_imm_res = dtk_stream_status(sub);
    }
    /* Scale DI completion delay by read size (~2.5 MB/s) so async DVD loads match real GameCube ordering. */
    di_deadline = g_time + 160 + (cmd == 0xa8 ? (u64)len * 16 : 0);
    g_di_busy = 1;
}
static void di_tick(void) {
    if (!di_deadline || g_time < di_deadline) return;
    di_deadline = 0;
    g_di_busy = 0;
    di[8] = di_imm_res;
    di[7] &= ~1u;
    di[5] += di[6]; di[6] = 0;
    di[0] |= 0x10;
    di_update();
}
static void di_write(u32 a, u32 v) {
    u32 i = (a & 0x3f) >> 2;
    if (i == 0) di[0] = ((di[0] & 0x54) & ~(v & 0x54)) | (v & 0x2b);
    else if (i == 1) di[1] = (di[1] & 4 & ~v) | (v & 2);
    else if (i < 10) { di[i] = v; if (i == 7 && (v & 1)) di_start(); }
    di_update();
}

/* ---- controller ports ---- */
static u32 si_ints(void) { u32 c = si[13]; return ((c >> 31 & 1) & (c >> 30 & 1)) | ((c >> 28 & 1) & (c >> 27 & 1)); }
static void si_poll_pads(void) {
    if (!(si[12] & 0x80)) return;
    if (((si[0] >> 16) & 0xff) == 0x40 && (si[0] & 3) == 1) {
        extern void platform_haptic(int hand, float strength, int ms);
        platform_haptic(0, 0.40f, 22);
        platform_haptic(1, 0.40f, 22);
    }
    Pad p; pad_read(&p, frame);
    si[1] = (u32)(p.buttons | 0x80) << 16 | (u32)p.sx << 8 | p.sy;
    si[2] = (u32)p.cx << 24 | (u32)p.cy << 16 | (u32)p.l << 8 | p.r;
    si[14] |= 0x20000000;
    si[13] |= 0x10000000;
    pi_set(INT_SI, (int)si_ints());
}
static void si_transfer(void) {
    if (g_verbose > 1) printf("[si transfer %08x cmd %08x poll %08x]\n", si[13], si[32], si[12]);
    u32 ch = si[13] >> 1 & 3, cmd = si[32] >> 24;
    u32 err = 0;
    if (ch != 0) err = 1;
    else if (cmd == 0x00 || cmd == 0xff) si[32] = 0x09000000;
    else if (cmd == 0x41 || cmd == 0x42) { si[32] = 0x00808080; si[33] = 0x80800000; si[34] = 0; }
    si[13] = (si[13] & ~0x20000001u) | 0x80000000u | err << 29;
    if (err) si[14] |= 0x08000000u >> (8 * ch); else si[14] &= ~(0x0f000000u >> (8 * ch));
    pi_set(INT_SI, (int)si_ints());
}
static u32 si_read(u32 a) {
    u32 i = (a & 0xff) >> 2;
    if (g_verbose > 1 && i < 15 && i != 13) printf("[si read %02x = %08x lr %08x]\n", i * 4, si[i], g_cpu->lr);
    if (i == 1 || i == 2) { si[14] &= ~0x20000000u; si[13] &= ~0x10000000u; pi_set(INT_SI, (int)si_ints()); }
    return si[i];
}
static void si_write(u32 a, u32 v) {
    u32 i = (a & 0xff) >> 2;
    if (g_verbose > 1) printf("[si write %02x = %08x at lr %08x]\n", i * 4, v, g_cpu->lr);
    if (i == 13) {
        si[13] = (si[13] & 0xb0000000u & ~(v & 0x80000000u)) | (v & 0x4fffffffu & ~1u);
        if (v & 1) si_transfer();
        pi_set(INT_SI, (int)si_ints());
    } else if (i == 14) si[14] &= ~(v & 0x0f0f0f0fu);
    else si[i] = v;
}

/* ---- serial bus: Slot A Memory Card (59-block / 512 KB, universal GC compatibility), settings SRAM, clock ---- */
#define MC_SIZE (512u << 10)
#define MC_SECTOR 8192u
static u8 sram[64];
static u8 *mc_data;
static char mc_path[600];
static u8 mc_cmd[16], mc_status = 0x41;
static u32 mc_cmd_len, mc_addr, mc_off;
static int mc_irq_en, mc_dirty, mc_need_irq;
static u32 exi_cmd, exi_pos;
static int exi_have;

static void mc_flush(void) {
    if (!mc_dirty || !mc_data) return;
    mc_dirty = 0;
    FILE *f = fopen(mc_path, "wb");
    if (f) { fwrite(mc_data, 1, MC_SIZE, f); fclose(f); }
}
static void mc_checksum(u8 *buf, u32 len, u16 *out_sum, u16 *out_inv) {
    u16 sum = 0, inv = 0;
    for (u32 i = 0; i < len; i += 2) {
        u16 w = (u16)((buf[i] << 8) | buf[i + 1]);
        sum += w;
        inv += (u16)~w;
    }
    if (sum == 0xffffu) sum = 0;
    if (inv == 0xffffu) inv = 0;
    *out_sum = sum;
    *out_inv = inv;
}
static void mc_put16(u8 *p, u16 v) { p[0] = (u8)(v >> 8); p[1] = (u8)v; }
static void mc_format_default(void) {
    memset(mc_data, 0xff, MC_SIZE);
    /* Block 0: Header (checksum covers 0x0000..0x01FB, stored at 0x01FC..0x01FF).
     * Keep serial (0x00..0x0B) and formatTime (0x0C..0x13) zeroed so VerifyID matches
     * zeroed sramEx->flashID[0] and sram->counterBias without prompting to format. */
    u8 *hdr = mc_data;
    memset(hdr, 0, 0x200);
    mc_put16(hdr + 0x20, 0);           /* deviceID */
    mc_put16(hdr + 0x22, 4);           /* sizeMbit = 4 (512 KB / 59 blocks) */
    mc_put16(hdr + 0x24, 0);           /* encoding = USA/EUR (Win1252) */
    u16 s, iv;
    mc_checksum(hdr, 0x1fc, &s, &iv);
    mc_put16(hdr + 0x1fc, s);
    mc_put16(hdr + 0x1fe, iv);
    /* Blocks 1 & 2: Directory + backup (checksum covers 0x0000..0x1FFB) */
    for (int b = 1; b <= 2; b++) {
        u8 *dir = mc_data + b * MC_SECTOR;
        mc_put16(dir + 0x1ffa, (u16)(b == 1 ? 1 : 0)); /* updateCounter */
        mc_checksum(dir, 0x1ffc, &s, &iv);
        mc_put16(dir + 0x1ffc, s);
        mc_put16(dir + 0x1ffe, iv);
    }
    /* Blocks 3 & 4: Block allocation map (FAT) + backup (checksum covers 0x0004..0x1FFF) */
    for (int b = 3; b <= 4; b++) {
        u8 *bat = mc_data + b * MC_SECTOR;
        memset(bat, 0, MC_SECTOR);
        mc_put16(bat + 4, (u16)(b == 3 ? 1 : 0)); /* updateCounter */
        mc_put16(bat + 6, 59);                    /* freeBlocks */
        mc_put16(bat + 8, 4);                     /* lastAlloc */
        mc_checksum(bat + 4, MC_SECTOR - 4, &s, &iv);
        mc_put16(bat + 0, s);
        mc_put16(bat + 2, iv);
    }
}
static void sram_init(void) {
    memset(sram, 0, sizeof sram);
    sram[0x13] = 0x04; /* OS_SOUND_MODE_STEREO */
    /* Valid OSSram header checksums for bytes 0x04..0x13 stored at 0x00..0x03. */
    u16 sum = 0, inv = 0;
    mc_checksum(sram + 4, 0x10, &sum, &inv);
    mc_put16(sram + 0, sum);
    mc_put16(sram + 2, inv);
    /* CARDMount checks sramEx->flashIDCheckSum[chan] == (~sum(flashID[chan][0..11]) & 0xff)
     * when the card reports CARD_STATUS_UNLOCKED (0x40). With zeroed flashIDs, ~0 == 0xff. */
    sram[0x14 + 38] = 0xff;
    sram[0x14 + 39] = 0xff;
}
static void mc_init(void) {
    sram_init();
    const char *d = getenv("NF_SAVE_DIR");
    snprintf(mc_path, sizeof mc_path, "%s/memcard.raw", d ? d : "build");
    mc_data = malloc(MC_SIZE);
    memset(mc_data, 0xff, MC_SIZE);
    FILE *f = fopen(mc_path, "rb");
    if (f) {
        if (fread(mc_data, 1, MC_SIZE, f) != MC_SIZE) fprintf(stderr, "short memcard read %s\n", mc_path);
        fclose(f);
    } else {
        mc_format_default();
        mc_dirty = 1;
        mc_flush();
    }
}
static void exi_update(void) {
    int on = 0;
    for (int i = 0; i < 3; i++) { u32 s = exi[i][0]; on |= (int)(((s >> 1) & s & 1) | (s >> 3 & s >> 2 & 1) | (s >> 11 & s >> 10 & 1)); }
    pi_set(INT_EXI, on);
}
static void mc_tick(void) {
    if (!mc_irq_deadline || g_time < mc_irq_deadline) return;
    mc_irq_deadline = 0;
    exi[0][0] |= 2;
    exi_update();
}
static u32 mc_decode_addr(const u8 *b) {
    return (((u32)(b[0] & 0x7f) << 17) | ((u32)b[1] << 9) | ((u32)(b[2] & 3) << 7) | (u32)(b[3] & 0x7f)) & (MC_SIZE - 1);
}
static u8 mc_byte(int write, u8 v) {
    if (!mc_data) return 0xff;
    if (write) {
        if (mc_cmd_len < sizeof mc_cmd) mc_cmd[mc_cmd_len] = v;
        u32 p = mc_cmd_len++;
        u8 op = mc_cmd[0];
        if (op == 0x89 && p == 0) { mc_status &= 0x41; }
        else if (op == 0x81 && p == 1) { mc_irq_en = v & 1; }
        else if (op == 0xf1 && p == 2) {
            u32 sa = (((u32)(mc_cmd[1] & 0x7f) << 17) | ((u32)mc_cmd[2] << 9)) & ~(MC_SECTOR - 1) & (MC_SIZE - 1);
            memset(mc_data + sa, 0xff, MC_SECTOR);
            mc_dirty = 1; mc_need_irq = 1;
        } else if (op == 0xf4 && p == 0) {
            memset(mc_data, 0xff, MC_SIZE);
            mc_dirty = 1; mc_need_irq = 1;
        } else if (op == 0xf2) {
            if (p == 4) { mc_addr = mc_decode_addr(mc_cmd + 1); mc_off = 0; }
            else if (p >= 5) {
                u32 base = mc_addr & ~127u;
                mc_data[(base + ((mc_addr + mc_off) & 127u)) & (MC_SIZE - 1)] = v;
                mc_off++; mc_dirty = 1; mc_need_irq = 1;
            }
        } else if (op == 0x52 && p == 4) {
            mc_addr = mc_decode_addr(mc_cmd + 1);
            mc_off = 0;
        }
        return 0xff;
    } else {
        u8 op = mc_cmd_len ? mc_cmd[0] : 0xff;
        if (op == 0x00) {
            static const u8 id[4] = { 0x00, 0x00, 0x00, 0x04 }; /* 59-block (4 Mbit / 512 KB) Memory Card */
            return id[(mc_off++) & 3];
        }
        if (op == 0x83) return mc_status;
        if (op == 0x52) {
            u32 a = (mc_addr + mc_off++) & (MC_SIZE - 1);
            return mc_data[a];
        }
        return 0xff;
    }
}
static u8 exi_byte(int ch, int write, u8 v) {
    u32 cs = exi[ch][0] >> 7 & 7;
    if (ch == 0 && cs == 1) return mc_byte(write, v);
    if (ch != 0 || cs != 2 || !exi_have) return 0;
    u32 base = (exi_cmd & 0x7fffffff) >> 6 & 0xffffff, off = exi_pos++;
    if ((exi_cmd & 0x7fffff00) == 0x20000000) return (u8)((u32)(0x2c000000 + g_time / TICKS_PER_SEC) >> (24 - 8 * (off & 3)));
    if ((exi_cmd & 0x7fff0000) == 0x20000000 || (exi_cmd & 0x7fffff00) == 0x20000100) {
        u32 p = (base - 0x800004 + off) & 63;
        if (write) sram[p] = v;
        return sram[p];
    }
    return 0;
}
static void exi_start(int ch) {
    u32 cr = exi[ch][3], mode = cr >> 2 & 3, cs = exi[ch][0] >> 7 & 7;
    if (cr & 2) {
        u32 a = 0x80000000u | (exi[ch][1] & 0x3ffffff);
        for (u32 i = 0; i < exi[ch][2]; i++) { u8 r = exi_byte(ch, mode == 1, g_mem[a + i]); if (mode == 0) g_mem[a + i] = r; }
    } else {
        u32 n = (cr >> 4 & 3) + 1, d = exi[ch][4], out = 0;
        if (mode != 0 && ch == 0 && cs == 2 && !exi_have && n == 4) { exi_cmd = d; exi_pos = 0; exi_have = 1; }
        else {
            for (u32 i = 0; i < n; i++) out |= (u32)exi_byte(ch, mode == 1, (u8)(d >> (24 - 8 * i))) << (24 - 8 * i);
            if (mode != 1) exi[ch][4] = out;
        }
    }
    exi[ch][3] &= ~1u;
    exi[ch][0] |= 8;
    exi_update();
}
static void exi_write(u32 a, u32 v) {
    u32 o = a & 0x3f, ch = o / 20, i = o % 20 / 4;
    if (ch > 2) return;
    if (i == 0) {
        u32 old = exi[ch][0];
        exi[ch][0] = (old & 0x80a & ~(v & 0x80a)) | (v & 0x27f5) | (ch == 0 ? 0x1000u : 0u);
        if (ch == 0 && ((old ^ v) & 0x380)) {
            exi_have = 0;
            if ((old >> 7 & 7) == 1 && (v >> 7 & 7) != 1) {
                mc_flush();
                if (mc_need_irq) { mc_need_irq = 0; if (mc_irq_en) mc_irq_deadline = g_time + 80; }
            }
            mc_cmd_len = 0; mc_off = 0;
        }
        exi_update();
    } else { exi[ch][i] = v; if (i == 3 && (v & 1)) exi_start((int)ch); }
}

/* ---- audio ---- */
static u64 ai_epoch, dma_next;
static u32 ai_base, ai_prev_cnt;
static u32 ai_rate(void) { return ai[0] & 2 ? 48000 : 32000; }
static u32 ai_count(void) { return (ai[0] & 1) ? ai_base + (u32)((g_time - ai_epoch) * ai_rate() / TICKS_PER_SEC) : ai_base; }
static u32 ai_read(u32 a) { return (a & 0xf) == 8 ? ai_count() : ai[(a & 0xf) >> 2]; }
static void ai_stream_tick(void) {
    if (!(ai[0] & 1)) return;
    u32 cur = ai_count();
    u32 trig = ai[2];
    if (trig && ai_prev_cnt < trig && cur >= trig) {
        ai[0] |= 8;
        pi_set(INT_AI, (ai[0] >> 3) & (ai[0] >> 2) & 1);
    }
    ai_prev_cnt = cur;
}
static void ai_write(u32 a, u32 v) {
    u32 i = (a & 0xf) >> 2;
    if (i == 0) {
        ai_base = v & 0x20 ? 0 : ai_count();
        if (v & 0x20) ai_prev_cnt = 0;
        ai_epoch = g_time;
        ai[0] = (v & ~0x28u) | (ai[0] & 8 & ~v);
        pi_set(INT_AI, (ai[0] >> 3) & (ai[0] >> 2) & 1);
    } else ai[i] = v;
    dtk_set_ai((int)(ai[0] & 1), (int)((ai[0] >> 1) & 1), (u8)(ai[1] & 0xff), (u8)((ai[1] >> 8) & 0xff));
}

#define MAILQ 16
static u32 mail[MAILQ], mail_n, dsp_task, dsp_boot, dsp_cmdlist, dsp_jaudio, dsp_last_m;
static u32 ja_words[8], ja_n, ja_want, ja_pb_addr, ja_voices, ja_coef_addr, ja_subframes_left;
static u32 ja_master_vol, ja_dst_l, ja_dst_r, ja_subframe_idx;
static void dsp_update(void) { u32 s = dsp[5]; pi_set(INT_DSP, (int)(((s >> 3) & (s >> 4) & 1) | ((s >> 5) & (s >> 6) & 1) | ((s >> 7) & (s >> 8) & 1))); }
static void mail_push(u32 m, int irq) { if (mail_n < MAILQ) mail[mail_n++] = m; if (irq) dsp[5] |= 0x80; dsp_update(); }
static u32 mail_read(int low) {
    u32 v = mail_n ? mail[0] : 0;
    if (!low) return v >> 16;
    if (mail_n) memmove(mail, mail + 1, --mail_n * 4);
    return v & 0xffff;
}
static void dsp_mail(u32 m) {
    if (g_verbose > 1) printf("[dsp mail %08x]\n", m);
    if (dsp_boot) {
        if (dsp_last_m == 0x80f3a002 && m != 0) {
            /* Pikmin / Nintendo JAudio v1 DSP microcode */
            if (m < 0x4000) dsp_jaudio = 1;
        }
        dsp_last_m = m;
        dsp_boot++;
        if (dsp_boot == 11) {
            dsp_boot = 0; dsp_task = 1; ja_n = ja_want = 0;
            mail_push(dsp_jaudio ? 0x88880000 : 0xdcd10000, dsp_jaudio ? 0 : 1);
        }
        return;
    }
    if (dsp_jaudio) {
        if ((m & 0xffff0000) == 0x80f30000) { dsp_boot = 2; dsp_last_m = m; ja_n = ja_want = 0; return; }
        if (m == 0xcdd10000) { mail_push(0xdcd10001, 0); return; }
        if (m == 0xcdd10002) { dsp_task = 0; mail_push(0x8071feed, 0); return; }
        if (ja_want == 0) {
            u8 tag = (u8)(m >> 24);
            if (m == 0) return;
            if (tag == 0x81) { ja_words[0] = m; ja_n = 1; ja_want = 5; return; }
            if (tag == 0x82) { ja_words[0] = m; ja_n = 1; ja_want = 3; return; }
            if (tag == 0x8b) { ja_words[0] = m; ja_n = 1; ja_want = 2; return; }
            /* 0x80000000 sync or other single-word JAudio commands */
            mail_push(0x88880000, 0);
            return;
        }
        if (ja_n < 8) ja_words[ja_n++] = m;
        if (ja_n >= ja_want) {
            u8 tag = (u8)(ja_words[0] >> 24);
            if (tag == 0x81) {
                ja_voices = ja_words[0] & 0xffff;
                ja_pb_addr = ja_words[1];
                ja_coef_addr = ja_words[3];
            } else if (tag == 0x82) {
                u32 subframes = (ja_words[0] >> 16) & 0xff;
                if (!subframes) subframes = 1;
                ja_master_vol = ja_words[0] & 0xffff;
                ja_dst_l = ja_words[1];
                ja_dst_r = ja_words[2];
                ja_subframe_idx = 0;
                ja_subframes_left = subframes;
                dsp_run_jaudio(ja_pb_addr, ja_voices, ja_coef_addr, 1, ja_master_vol, ja_dst_l, ja_dst_r, aram);
                ja_irq_deadline = g_time + 3000;
            }
            ja_n = ja_want = 0;
            mail_push(0x88880000, 0);
        }
        return;
    }
    if ((m & 0xffff0000) == 0x80f30000) { dsp_boot = 2; dsp_last_m = m; return; }
    if ((m & 0xffff0000) == 0xbabe0000) { dsp_cmdlist = 1; return; }
    if (dsp_cmdlist) { dsp_cmdlist = 0; dsp_run_ax(m, aram); mail_push(0xdcd10002, 1); return; }
    if (m == 0xcdd10000) mail_push(0xdcd10001, 1);
    else if (m == 0xcdd10001) dsp_boot = 1;
    else if (m == 0xcdd10002) { dsp_task = 0; mail_push(0x8071feed, 0); }
}
static void ja_tick(void) {
    if (!ja_irq_deadline || g_time < ja_irq_deadline) return;
    dsp[5] |= 0x80;
    dsp_update();
    if (ja_subframes_left > 1) {
        ja_subframes_left--;
        ja_subframe_idx++;
        dsp_run_jaudio(ja_pb_addr, ja_voices, ja_coef_addr, 1, ja_master_vol,
                       ja_dst_l + ja_subframe_idx * 160u, ja_dst_r + ja_subframe_idx * 160u, aram);
        ja_irq_deadline = g_time + 3000;
    } else {
        ja_subframes_left = 0;
        ja_irq_deadline = 0;
    }
}
static u64 dma_ticks(void) { u32 n = dsp[0x1b] & 0x7fff; return (u64)(n ? n : 1) * 8 * TICKS_PER_SEC / 32000; }
static void ai_dma_tick(void) {
    if (!(dsp[0x1b] & 0x8000) || g_time < dma_next) return;
    u32 addr = (u32)(dsp[0x18] & 0x3ff) << 16 | (dsp[0x19] & 0xffe0);
    u32 bytes = (dsp[0x1b] & 0x7fff) * 32;
    if (bytes) audio_dma(g_mem + 0x80000000u + addr, bytes);
    dma_next = g_time + dma_ticks();
    dsp[5] |= 8;
    dsp_update();
}
static u32 dsp_read(u32 a) {
    u32 i = (a & 0x3f) >> 1;
    switch (i) {
    case 0: case 1: return 0;
    case 2: return mail_read(0);
    case 3: return mail_read(1);
    case 0xb: return 1;
    case 0x1d: { u64 left = dma_next > g_time ? dma_next - g_time : 0; return (u32)(left * 32000 / 8 / TICKS_PER_SEC); }
    default: return dsp[i];
    }
}
static void dsp_write(u32 a, u32 v) {
    u32 i = (a & 0x3f) >> 1;
    u16 old = dsp[i];
    if (i == 5) {
        dsp[5] = (u16)(((old & 0xa8) & ~v) | (v & 0xf57 & ~1u));
        dsp[5] &= (u16)~0x600u;
        if (v & 1) { mail_n = 0; dsp_boot = dsp_cmdlist = 0; }
        if ((v & 1) || ((old & 4) && !(v & 4))) { mail_n = 0; mail_push(0x8071feed, 0); }
        if (v & 0x800) dsp[5] |= 0x800;
        dsp_update();
        return;
    }
    dsp[i] = (u16)v;
    if (i == 1) dsp_mail((u32)dsp[0] << 16 | dsp[1]);
    else if (i == 0x15) {
        u32 mm = (u32)(dsp[0x10] & 0x3ff) << 16 | dsp[0x11], ar = (u32)(dsp[0x12] & 0x3ff) << 16 | dsp[0x13];
        u32 n = (u32)(dsp[0x14] & 0x3ff) << 16 | dsp[0x15];
        if (ar + n <= sizeof aram) {
            if (dsp[0x14] & 0x8000) memcpy(g_mem + 0x80000000u + mm, aram + ar, n); else memcpy(aram + ar, g_mem + 0x80000000u + mm, n);
        }
        dsp[0x14] = dsp[0x15] = 0;
        dsp[5] |= 0x20;
        dsp_update();
    } else if (i == 0x1b && (v & 0x8000) && !(old & 0x8000)) dma_next = g_time + dma_ticks();
}

/* ---- dispatch ---- */
static u16 pe[16], mi[64];
void gx_pe(int finish, u32 token) {
    if (finish) { pe[5] |= 8; } else { pe[7] = (u16)token; pe[5] |= 4; }
    pi_set(INT_PE_FINISH, (pe[5] >> 3) & (pe[5] >> 1) & 1);
    pi_set(INT_PE_TOKEN, (pe[5] >> 2) & pe[5] & 1);
}
static u32 half(u32 a);
static void put_half(u32 a, u32 v);

static u32 half(u32 a) {
    switch (a >> 12 & 0xf) {
    case 0: return gx_cp_read(a);
    case 1: return pe[a >> 1 & 15];
    case 2: return vi_read(a);
    case 4: return mi[a >> 1 & 63];
    case 5: return dsp_read(a);
    }
    return 0;
}
static u16 cp_regs[64];
static int cp_bp, cp_bp_armed;
static void cp_fire_bp(void) {
    if (cp_bp_armed && (cp_regs[1] & 0x22) == 0x22) { cp_bp_armed = 0; cp_bp = 1; pi_set(INT_CP, 1); }
}
static void cp_drain(void) {
    if ((cp_regs[1] & 1) && !(cp_regs[1] & 0x10)) {
        u32 base = ((u32)cp_regs[0x11] << 16 | cp_regs[0x10]) & 0x03ffffe0u;
        u32 end  = ((u32)cp_regs[0x13] << 16 | cp_regs[0x12]) & 0x03ffffe0u;
        u32 wp   = ((u32)cp_regs[0x1b] << 16 | cp_regs[0x1a]) & 0x03ffffe0u;
        u32 rp   = ((u32)cp_regs[0x1d] << 16 | cp_regs[0x1c]) & 0x03ffffe0u;
        u32 dist = ((u32)cp_regs[0x19] << 16 | cp_regs[0x18]) & 0x03ffffe0u;
        if (end > base && (rp != wp || dist)) {
            u32 limit = (end - base) + 64;
            while ((rp != wp || dist) && limit) {
                for (u32 o = 0; o < 32; o += 4) gx_write(rd32(0x80000000u + rp + o), 4);
                rp = rp == end ? base : rp + 32;
                if (dist >= 32) dist -= 32; else dist = 0;
                limit = limit > 32 ? limit - 32 : 0;
            }
            cp_regs[0x1c] = (u16)rp; cp_regs[0x1d] = (u16)(rp >> 16);
            cp_regs[0x18] = (u16)dist; cp_regs[0x19] = (u16)(dist >> 16);
        }
    }
    if (cp_bp_armed && g_di_busy && (cp_regs[1] & 0x22) == 0x22) { cp_bp_armed = 0; cp_bp = 1; pi_set(INT_CP, 1); }
}
u16 gx_cp_read(u32 a) { u32 i = a >> 1 & 63; return i == 0 ? (u16)(0x0c | (cp_bp ? 0x10 : 0)) : cp_regs[i]; }
static void put_half(u32 a, u32 v) {
    switch (a >> 12 & 0xf) {
    case 0: {
        u32 i = a >> 1 & 63;
        cp_regs[i] = (u16)v;
        if (i == 1) {
            if ((v & 0x22) == 0x22) cp_bp_armed = 1;
            else { cp_bp = 0; cp_bp_armed = 0; pi_set(INT_CP, 0); }
        } else if (i == 2) { cp_bp = 0; pi_set(INT_CP, 0); }
        break;
    }
    case 1: {
        u32 i = a >> 1 & 15;
        if (i == 5) {
            pe[5] = (u16)((pe[5] & 0xc & ~v) | (v & 3));
            pi_set(INT_PE_FINISH, (pe[5] >> 3) & (pe[5] >> 1) & 1);
            pi_set(INT_PE_TOKEN, (pe[5] >> 2) & pe[5] & 1);
        } else pe[i] = (u16)v;
        break;
    }
    case 2: vi_write(a, v); break;
    case 4: mi[a >> 1 & 63] = (u16)v; break;
    case 5: dsp_write(a, v); break;
    }
}

/* While the CP is not linked to the CPU FIFO, the game is recording a display list:
   32-byte bursts go to memory at the PI write pointer. */
#define CP_LINKED (cp_regs[1] & 0x10)
#define PI_WRAPPED 0x04000000u
static u8 gather[32];
static u32 gathered;
static void gather_write(u32 v, int size) {
    while (size--) {
        gather[gathered++] = (u8)(v >> size * 8);
        if (gathered < 32) continue;
        gathered = 0;
        u32 at = pi_fifo[2] & 0x03ffffe0u;
        memcpy(g_mem + 0x80000000u + at, gather, 32);
        pi_fifo[2] = at == (pi_fifo[1] & 0x03ffffe0u) ? (pi_fifo[0] & 0x03ffffe0u) | PI_WRAPPED : (at + 32) | (pi_fifo[2] & PI_WRAPPED);
    }
}

u32 io_read(u32 a, int size) {
    g_time += 8;
    u32 page = a >> 8 & 0xff;
    if (page == 0x30) {
        u32 i = a & 0xff;
        if (i == 0) return pi_cause | 0x10000;
        if (i == 4) return pi_mask;
        if (i >= 0xc && i < 0x18) return pi_fifo[(i - 0xc) >> 2];
        if (i == 0x2c) return 0x20000000;
        return 0;
    }
    if (page == 0x60) return di[(a & 0x3f) >> 2 > 9 ? 9 : (a & 0x3f) >> 2];
    if (page == 0x64) return si_read(a);
    if (page == 0x68) { u32 o = a & 0x3f; return o < 60 ? exi[o / 20][o % 20 / 4] : 0; }
    if (page == 0x6c) return ai_read(a);
    if (size == 4) return half(a) << 16 | half(a + 2);
    return half(a);
}

void io_write(u32 a, u32 v, int size) {
    if ((a & 0xfffff000) == 0xcc008000) {
        if (CP_LINKED) { gathered = 0; gx_write(v, size); } else gather_write(v, size);
        return;
    }
    u32 page = a >> 8 & 0xff;
    if (page == 0x30) {
        u32 i = a & 0xff;
        if (i == 0) pi_cause &= ~(v & 3);
        else if (i == 4) pi_mask = v;
        else if (i >= 0xc && i < 0x18) pi_fifo[(i - 0xc) >> 2] = v;
    } else if (page == 0x60) di_write(a, v);
    else if (page == 0x64) si_write(a, v);
    else if (page == 0x68) exi_write(a, v);
    else if (page == 0x6c) ai_write(a, v);
    else if (size == 4) { put_half(a, v >> 16); put_half(a + 2, v & 0xffff); }
    else put_half(a, v);
}
void io_write64(u32 a, u64 v) { io_write(a, (u32)(v >> 32), 4); io_write(a + 4, (u32)v, 4); }

void cache_zero(u32 a) { if ((a & 0xf0000000) != 0xe0000000 || g_mem) memset(g_mem + (a & ~31u), 0, 32); }
void locked_cache_dma(Cpu *c) {
    u32 mem = 0x80000000u | (c->dmau & 0x03ffffe0u), lc = c->dmal & 0xffffffe0u;
    u32 n = ((c->dmau & 31) << 2 | (c->dmal >> 2 & 3)) * 32;
    if (!n) n = 128 * 32;
    if (c->dmal & 0x10) memcpy(g_mem + lc, g_mem + mem, n); else memcpy(g_mem + mem, g_mem + lc, n);
    c->dmal &= ~2u;
}

void hw_init(void) {
    exi[0][0] = 0x1000u; /* Slot A Memory Card present */
    mc_init();
    last_line = g_time / LINE_TICKS;
}

void hw_dump(void) {
    fprintf(stderr, "pi cause %08x mask %08x msr %08x; vi", pi_cause, pi_mask, g_cpu->msr);
    for (int i = 0; i < 0x20; i++) fprintf(stderr, " %04x", vi[i]);
    fprintf(stderr, "\ndsp"); for (int i = 0; i < 32; i++) fprintf(stderr, " %04x", dsp[i]);
    fprintf(stderr, "\n");
    if (g_verbose) { extern void os_dump_fibers(void); os_dump_fibers(); }
}

void watch_print(void) {
    static u32 at[16]; static int n = -1;
    if (n < 0) { n = 0; for (const char *s = getenv("NF_WATCH"); s && n < 16; s = strchr(s, ',') ? strchr(s, ',') + 1 : 0) at[n++] = (u32)strtoul(s, 0, 16); }
    if (!n) return;
    printf("[watch %u:", frame); for (int i = 0; i < n; i++) printf(" %08x", rd32(at[i])); printf("]\n");
}
