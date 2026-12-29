/* Super Monkey Ball AR/VR settings board + floating notice overlay + stage grab indicators. */
#include "vr.h"
#include "list.h"
#include "font.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

typedef struct { const char *name; struct { const char *text; int value; } o[6]; } Row;
static const Row rows[S_COUNT] = {
    { "View mode", {
        { "Floating AR", VIEW_DOLLHOUSE },
        { "3D AR Window", VIEW_WINDOW },
        { "Floating screen", VIEW_SCREEN },
        { "Full VR", VIEW_VR },
    } },
    { "Garden camera", {
        { "Stationary", 0 },
        { "Follow Olimar", 1 },
    } },
    { "HUD display", {
        { "AR Windows", 0 },
        { "AR Panel", 1 },
        { "Head-locked", 2 },
    } },
    { "Pointer aim", {
        { "Hand Ray (On)", 0 },
        { "Stick Only", 1 },
    } },
    { "Hand tilt sens", {
        { "Normal (28 deg)", 28 },
        { "Snappy (20 deg)", 20 },
        { "Gentle (38 deg)", 38 },
    } },
    { "Stage size", {
        { "Compact (65%)", 65 },
        { "Tabletop (100%)", 100 },
        { "Large (140%)", 140 },
        { "Giant (200%)", 200 },
    } },
    { "Diorama crop", {
        { "Terrarium (Float)", 0 },
        { "Full Garden", 1 },
    } },
    { "Passthrough", { { "On", 1 }, { "Dark theater", 0 } } },
    { "Dominant hand", { { "Right", 1 }, { "Left", 0 } } },
};

int g_set[S_COUNT] = {
    [S_VIEW]        = 0, /* Floating AR (VIEW_DOLLHOUSE) */
    [S_CAM]         = 1, /* Follow Olimar (default for Pikmin's larger garden maps) */
    [S_HUD]         = 1, /* World-locked transparent AR Panel (cleanest for Pikmin HUD & dialogue!) */
    [S_TILT]        = 0, /* Hand + Stick */
    [S_SENS]        = 0, /* Normal (28 deg) */
    [S_SCALE]       = 1, /* Tabletop (100%) */
    [S_BG]          = 0, /* Hidden (pure floating stage!) */
    [S_PASSTHROUGH] = 0, /* On */
    [S_HAND]        = 0, /* Right */
};
int g_settings_open;

static int s_line;
static u32 s_repeat;
static Pose s_board;

static int options(int s) {
    int n = 0;
    while (n < 6 && rows[s].o[n].text) n++;
    return n;
}

int settings_value(int s) {
    int i = g_set[s];
    if (i < 0 || i >= options(s)) i = 0;
    return rows[s].o[i].value;
}

static FILE *cfg_file(const char *mode) {
    char p[600];
    const char *d = getenv("SMB_SAVE_DIR");
    if (!d) d = getenv("LM_SAVE_DIR");
    if (!d) d = getenv("NF_SAVE_DIR");
    snprintf(p, sizeof p, "%s/pikmin-ar-settings-v1.txt", d ? d : "build");
    return fopen(p, mode);
}

void settings_load(void) {
    FILE *f = cfg_file("r");
    if (!f) return;
    int s, v;
    while (fscanf(f, "%d %d", &s, &v) == 2) {
        if (s >= 0 && s < S_COUNT && v >= 0 && v < options(s)) g_set[s] = v;
    }
    fclose(f);
    g_dollhouse.scale = settings_value(S_SCALE) / 100.0f;
}

static void settings_save(void) {
    FILE *f = cfg_file("w");
    if (!f) return;
    for (int s = 0; s < S_COUNT; s++) fprintf(f, "%d %d\n", s, g_set[s]);
    fclose(f);
}

void settings_open(int page) {
    g_settings_open = page;
    s_line = 0;
    if (page) {
        Pose h = g_vrs.head;
        float fwd[3] = { -h.m[2][0], 0.0f, -h.m[2][2] };
        float len = sqrtf(fwd[0] * fwd[0] + fwd[2] * fwd[2]);
        if (len < 1e-4f) { fwd[0] = 0; fwd[2] = -1; } else { fwd[0] /= len; fwd[2] /= len; }
        s_board.p[0] = h.p[0] + fwd[0] * 1.30f;
        s_board.p[1] = h.p[1];
        s_board.p[2] = h.p[2] + fwd[2] * 1.30f;
        float yaw = atan2f(-fwd[0], -fwd[2]);
        float c = cosf(yaw), s = sinf(yaw);
        s_board.m[0][0] = c;  s_board.m[0][1] = 0; s_board.m[0][2] = -s;
        s_board.m[1][0] = 0;  s_board.m[1][1] = 1; s_board.m[1][2] = 0;
        s_board.m[2][0] = s;  s_board.m[2][1] = 0; s_board.m[2][2] = c;
    }
}

void settings_input(const VrInput *in) {
    if (s_repeat > 0) { s_repeat--; return; }
    float sx = in->stick[0][0], sy = in->stick[0][1];
    if (fabsf(sx) < 0.25f) sx = in->stick[1][0];
    if (fabsf(sy) < 0.25f) sy = in->stick[1][1];
    if (sy > 0.6f) { s_line = (s_line + S_COUNT + 1) % (S_COUNT + 2); s_repeat = 14; }
    else if (sy < -0.6f) { s_line = (s_line + 1) % (S_COUNT + 2); s_repeat = 14; }
    else if (fabsf(sx) > 0.6f && s_line < S_COUNT) {
        int dir = sx > 0 ? 1 : -1;
        int n = options(s_line);
        g_set[s_line] = (g_set[s_line] + n + dir) % n;
        if (s_line == S_SCALE) g_dollhouse.scale = settings_value(S_SCALE) / 100.0f;
        if (s_line == S_VIEW) play_recentre();
        settings_save();
        s_repeat = 16;
    } else if (in->buttons & (T_A | T_STICK0 | T_STICK1)) {
        if (s_line == S_COUNT) { play_recentre(); settings_open(PAGE_CLOSED); }
        else if (s_line == S_COUNT + 1) settings_open(PAGE_CLOSED);
        else {
            int n = options(s_line);
            g_set[s_line] = (g_set[s_line] + 1) % n;
            if (s_line == S_SCALE) g_dollhouse.scale = settings_value(S_SCALE) / 100.0f;
            if (s_line == S_VIEW) play_recentre();
            settings_save();
        }
        s_repeat = 18;
    } else if (in->buttons & T_B) {
        settings_open(PAGE_CLOSED);
        s_repeat = 18;
    }
}

/* ---- Minimal Blob UI helpers (matches gpu.c UiVertex layout) ---- */
static void push_verts(Blob *ui, const UiVertex *v, u32 n) {
    u32 bytes = n * (u32)sizeof(UiVertex);
    if (ui->n + bytes > ui->cap) {
        u32 cap = ui->cap ? ui->cap * 2 : 4096;
        while (cap < ui->n + bytes) cap *= 2;
        ui->p = realloc(ui->p, cap);
        ui->cap = cap;
    }
    memcpy(ui->p + ui->n, v, bytes);
    ui->n += bytes;
}

static void put_pt(UiVertex *o, const Pose *at, float x, float y, float z, float u, float v, u32 c) {
    for (int i = 0; i < 3; i++) o->p[i] = at->p[i] + x * at->m[0][i] + y * at->m[1][i] + z * at->m[2][i];
    o->uv[0] = u; o->uv[1] = v;
    o->c[0] = (u8)(c >> 24); o->c[1] = (u8)(c >> 16); o->c[2] = (u8)(c >> 8); o->c[3] = (u8)c;
}

void ui_box(Blob *ui, const Pose *at, float x0, float y0, float x1, float y1, u32 c) {
    UiVertex v[6];
    put_pt(&v[0], at, x0, y0, 0, -1, 0, c);
    put_pt(&v[1], at, x1, y0, 0, -1, 0, c);
    put_pt(&v[2], at, x1, y1, 0, -1, 0, c);
    put_pt(&v[3], at, x0, y0, 0, -1, 0, c);
    put_pt(&v[4], at, x1, y1, 0, -1, 0, c);
    put_pt(&v[5], at, x0, y1, 0, -1, 0, c);
    push_verts(ui, v, 6);
}

float ui_text_width(const char *s, float size) {
    float w = 0;
    for (; s && *s; s++) {
        unsigned char ch = (unsigned char)*s;
        if (ch < 32 || ch > 126) ch = ' ';
        w += font_glyph[ch - 32][3];
    }
    return w / 64 / FONT_SIZE * size;
}

void ui_text(Blob *ui, const Pose *at, float x, float y, float size, const char *s, u32 c) {
    if (!s) return;
    float k = size / FONT_SIZE, z = 0.002f;
    for (; *s; s++) {
        unsigned char ch = (unsigned char)*s;
        if (ch < 32 || ch > 126) ch = ' ';
        const unsigned short *g = font_glyph[ch - 32];
        float w = g[2], h = FONT_CELL;
        float x0 = x - 2 * k, x1 = x + (w - 2) * k;
        float y0 = y - h * k / 2, y1 = y + h * k / 2;
        float u0 = (float)g[0] / FONT_W, v0 = (float)g[1] / FONT_H;
        float u1 = (float)(g[0] + w) / FONT_W, v1 = (float)(g[1] + FONT_CELL) / FONT_H;
        UiVertex v[6];
        put_pt(&v[0], at, x0, y0, z, u0, v1, c);
        put_pt(&v[1], at, x1, y0, z, u1, v1, c);
        put_pt(&v[2], at, x1, y1, z, u1, v0, c);
        put_pt(&v[3], at, x0, y0, z, u0, v1, c);
        put_pt(&v[4], at, x1, y1, z, u1, v0, c);
        put_pt(&v[5], at, x0, y1, z, u0, v0, c);
        push_verts(ui, v, 6);
        x += (float)g[3] / 64 * k;
    }
}

void settings_draw(Blob *ui) {
    /* 3D AR Laser Pointer & Glowing Ground Reticle for Pikmin throwing & whistling */
    if (!g_settings_open && vr_stereo() && g_pointer.active) {
        u32 col = (g_pointer.action == 2) ? 0x50e8ffe0u
                : (g_pointer.action == 1) ? 0xffd848e0u
                : 0x60ff88c8u;
        const float *a = g_pointer.origin, *b = g_pointer.hit;
        float dx = b[0] - a[0], dy = b[1] - a[1], dz = b[2] - a[2];
        float len = sqrtf(dx * dx + dy * dy + dz * dz);
        if (len > 0.02f) {
            float fx = dx / len, fy = dy / len, fz = dz / len;
            /* Orthonormal right/up axes perpendicular to the laser beam */
            float ux = 0.0f, uy = 1.0f, uz = 0.0f;
            if (fabsf(fy) > 0.95f) { ux = 1.0f; uy = 0.0f; }
            float rx = fy * uz - fz * uy, ry = fz * ux - fx * uz, rz = fx * uy - fy * ux;
            float rl = sqrtf(rx * rx + ry * ry + rz * rz);
            if (rl > 1e-5f) { rx /= rl; ry /= rl; rz /= rl; }
            float vx = ry * fz - rz * fy, vy = rz * fx - rx * fz, vz = rx * fy - ry * fx;
            const float w = 0.0022f;
            float axes[2][3] = { { rx * w, ry * w, rz * w }, { vx * w, vy * w, vz * w } };
            for (int k = 0; k < 2; k++) {
                float ox = axes[k][0], oy = axes[k][1], oz = axes[k][2];
                UiVertex q[6];
                u8 rgba[4] = { (u8)(col >> 24), (u8)(col >> 16), (u8)(col >> 8), (u8)col };
                UiVertex p0 = { { a[0] - ox, a[1] - oy, a[2] - oz }, { -1, 0 }, { rgba[0], rgba[1], rgba[2], (u8)(rgba[3] / 2) } };
                UiVertex p1 = { { a[0] + ox, a[1] + oy, a[2] + oz }, { -1, 0 }, { rgba[0], rgba[1], rgba[2], (u8)(rgba[3] / 2) } };
                UiVertex p2 = { { b[0] + ox, b[1] + oy, b[2] + oz }, { -1, 0 }, { rgba[0], rgba[1], rgba[2], rgba[3] } };
                UiVertex p3 = { { b[0] - ox, b[1] - oy, b[2] - oz }, { -1, 0 }, { rgba[0], rgba[1], rgba[2], rgba[3] } };
                q[0] = p0; q[1] = p1; q[2] = p2; q[3] = p0; q[4] = p2; q[5] = p3;
                push_verts(ui, q, 6);
            }
        }
        /* Glowing ground target ring (16-segment annulus) on the terrarium floor */
        float r0 = (g_pointer.action == 2) ? 0.032f : 0.018f;
        float r1 = r0 + 0.0055f;
        u8 rgba[4] = { (u8)(col >> 24), (u8)(col >> 16), (u8)(col >> 8), 235 };
        for (int i = 0; i < 16; i++) {
            float a0 = (float)i * (6.2831853f / 16.0f), a1 = (float)(i + 1) * (6.2831853f / 16.0f);
            float c0 = cosf(a0), s0 = sinf(a0), c1 = cosf(a1), s1 = sinf(a1);
            UiVertex v0 = { { b[0] + r0 * c0, b[1], b[2] + r0 * s0 }, { -1, 0 }, { rgba[0], rgba[1], rgba[2], rgba[3] } };
            UiVertex v1 = { { b[0] + r1 * c0, b[1], b[2] + r1 * s0 }, { -1, 0 }, { rgba[0], rgba[1], rgba[2], rgba[3] } };
            UiVertex v2 = { { b[0] + r1 * c1, b[1], b[2] + r1 * s1 }, { -1, 0 }, { rgba[0], rgba[1], rgba[2], rgba[3] } };
            UiVertex v3 = { { b[0] + r0 * c1, b[1], b[2] + r0 * s1 }, { -1, 0 }, { rgba[0], rgba[1], rgba[2], rgba[3] } };
            UiVertex q[6] = { v0, v1, v2, v0, v2, v3 };
            push_verts(ui, q, 6);
        }
    }
    if (!g_settings_open && vr_stereo() && settings_value(S_VIEW) == VIEW_WINDOW && vr_passthrough()) {
        float sc = g_dollhouse.scale > 0.05f ? g_dollhouse.scale : 1.0f;
        float hw = 0.85f * sc, hh = 0.64f * sc, t = 0.012f;
        Pose w = { { 0.0f, 0.0f, -1.60f }, { { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } } };
        u32 col = 0xffd22acc; /* Banana gold portal frame */
        ui_box(ui, &w, -hw - t,  hh,      hw + t,  hh + t, col);
        ui_box(ui, &w, -hw - t, -hh - t,  hw + t, -hh,     col);
        ui_box(ui, &w, -hw - t, -hh,     -hw,      hh,     col);
        ui_box(ui, &w,  hw,     -hh,      hw + t,  hh,     col);
    } else if (!g_settings_open && vr_stereo() && settings_value(S_VIEW) == VIEW_DOLLHOUSE && g_dollhouse.grabbing && vr_passthrough()) {
        /* Show golden anchor ring while actively moving/scaling/spinning the floating stage. */
        float sc = g_dollhouse.scale > 0.05f ? g_dollhouse.scale : 1.0f;
        float r = 0.55f * sc, t = 0.010f;
        Pose base = { { 0.0f, -0.32f, -0.78f }, { { 1, 0, 0 }, { 0, 0, -1 }, { 0, 1, 0 } } };
        u32 col = 0xffd22abb;
        ui_box(ui, &base, -r - t,  r,      r + t,  r + t, col);
        ui_box(ui, &base, -r - t, -r - t,  r + t, -r,     col);
        ui_box(ui, &base, -r - t, -r,     -r,      r,     col);
        ui_box(ui, &base,  r,     -r,      r + t,  r,     col);
    }
    if (!g_settings_open) return;
    const float hw = 0.60f, rh = 0.066f, ts = 0.030f;
    const float top = 0.40f, first = top - 0.12f;
    const float bot = first - (float)(S_COUNT + 3) * rh - 0.06f;
    ui_box(ui, &s_board, -hw, bot, hw, top, 0x101824e2);
    ui_box(ui, &s_board, -hw, top - 0.008f, hw, top, 0x58e068ff); /* Pikmin leaf-green accent bar */
    ui_text(ui, &s_board, -hw + 0.04f, top - 0.062f, 0.036f, "Pikmin AR", 0xffffffff);
    for (int i = 0; i < S_COUNT + 2; i++) {
        float y = first - (float)i * rh;
        if (i == s_line) ui_box(ui, &s_board, -hw + 0.02f, y - 0.018f, hw - 0.02f, y + 0.034f, 0x5c4a12ee);
        if (i < S_COUNT) {
            ui_text(ui, &s_board, -hw + 0.04f, y, ts, rows[i].name, 0xe8f0f2ff);
            const char *val = rows[i].o[g_set[i]].text;
            float vw = ui_text_width(val, ts);
            ui_text(ui, &s_board, hw - 0.04f - vw, y, ts, val, 0xffe066ff);
        } else {
            const char *lbl = (i == S_COUNT) ? "Recentre stage" : "Close";
            ui_text(ui, &s_board, -hw + 0.04f, y, ts, lbl, 0xffffffff);
        }
    }
    /* Quick control hint footer */
    float hy = first - (float)(S_COUNT + 2) * rh - 0.01f;
    ui_text(ui, &s_board, -hw + 0.04f, hy, 0.021f, "Point hand: Aim Throw/Whistle  |  Both Grips: Move/Scale  |  A/B: Throw/Whistle", 0xb8c8d8ff);
}

void message_draw(Blob *ui, const char *lines) {
    if (!lines) return;
    printf("[notice] %s\n", lines);
    Pose at = { { 0, 0, -1.6f }, { { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } } };
    ui_box(ui, &at, -0.78f, -0.35f, 0.78f, 0.35f, 0x101820e8);
    float y = 0.22f;
    const char *p = lines;
    while (*p && y > -0.30f) {
        const char *nl = strchr(p, '\n');
        char buf[160];
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        if (len >= sizeof buf) len = sizeof buf - 1;
        memcpy(buf, p, len);
        buf[len] = 0;
        ui_text(ui, &at, -0.70f, y, 0.032f, buf, 0xffffffff);
        y -= 0.056f;
        p = nl ? nl + 1 : p + len;
    }
}
