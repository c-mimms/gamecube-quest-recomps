/* Luigi's Mansion AR/VR settings board + floating notice overlay + 3D AR Window frame. */
#include "vr.h"
#include "list.h"
#include "font.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

typedef struct { const char *name; struct { const char *text; int value; } o[6]; } Row;
static const Row rows[S_COUNT] = {
    { "View mode", {
        { "3D AR Window", VIEW_WINDOW },
        { "Dollhouse AR", VIEW_DOLLHOUSE },
        { "Floating screen", VIEW_SCREEN },
        { "Full VR", VIEW_VR },
    } },
    { "Dollhouse size", {
        { "Tiny (50%)", 50 },
        { "Tabletop (100%)", 100 },
        { "Large (150%)", 150 },
        { "Jumbo (220%)", 220 },
    } },
    { "Roof cutaway", {
        { "Off", 0 },
        { "Auto roof peel", 1 },
        { "Luigi cone", 2 },
        { "Roof + Cone", 3 },
    } },
    { "HUD", {
        { "In Frame", 2 },
        { "Floating", 1 },
        { "Off", 0 },
    } },
    { "3D Frame", { { "Ornate", 1 }, { "Off", 0 } } },
    { "Peeking Boos", { { "On", 1 }, { "Off", 0 } } },
    { "Wall Portraits", { { "On", 1 }, { "Off", 0 } } },
    { "Fog & Lightning", { { "On", 1 }, { "Off", 0 } } },
    { "Vacuum motion aim", { { "Off", 0 }, { "On", 1 } } },
    { "Turning", { { "Quick 30", 30 }, { "Quick 45", 45 }, { "Smooth", 0 } } },
    { "Passthrough", { { "On", 1 }, { "Dark theater", 0 } } },
    { "Height", { { "Normal", 0 }, { "+10 cm", 10 }, { "-10 cm", -10 } } },
    { "Dominant hand", { { "Right", 1 }, { "Left", 0 } } },
};

int g_set[S_COUNT] = {
    [S_VIEW] = VIEW_DOLLHOUSE, /* Start in World-Locked Dollhouse AR over passthrough */
    [S_SCALE] = 1,
    [S_SLICE] = 1,             /* Auto roof peel */
    [S_HUD] = 0,               /* In Frame (value 2) */
    [S_FRAME] = 0,             /* Ornate (value 1) */
    [S_BOOS] = 0,              /* On (value 1) */
    [S_PORTRAITS] = 0,         /* On (value 1) */
    [S_ATMOS] = 0,             /* On (value 1) */
    [S_MOTION_AIM] = 0,        /* Off by default; toggleable in menu */
    [S_TURN] = 0,
    [S_PASSTHROUGH] = 0,       /* On */
    [S_HEIGHT] = 0,
    [S_HAND] = 0,              /* Right */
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
    const char *d = getenv("LM_SAVE_DIR");
    if (!d) d = getenv("NF_SAVE_DIR");
    snprintf(p, sizeof p, "%s/lm-vr-settings-v2.txt", d ? d : "build");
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
        /* Place the board 1.35 m directly in front of the player's current head pose. */
        Pose h = g_vrs.head;
        float fwd[3] = { -h.m[2][0], 0.0f, -h.m[2][2] };
        float len = sqrtf(fwd[0] * fwd[0] + fwd[2] * fwd[2]);
        if (len < 1e-4f) { fwd[0] = 0; fwd[2] = -1; } else { fwd[0] /= len; fwd[2] /= len; }
        s_board.p[0] = h.p[0] + fwd[0] * 1.35f;
        s_board.p[1] = h.p[1];
        s_board.p[2] = h.p[2] + fwd[2] * 1.35f;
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
    if (!g_settings_open) return;
    const float hw = 0.56f, rh = 0.052f, ts = 0.026f;
    const float top = 0.44f, first = top - 0.10f;
    const float bot = first - (float)(S_COUNT + 2) * rh - 0.04f;
    ui_box(ui, &s_board, -hw, bot, hw, top, 0x101820dd);
    ui_box(ui, &s_board, -hw, top - 0.008f, hw, top, 0x42d66cff); /* Luigi green accent bar */
    ui_text(ui, &s_board, -hw + 0.04f, top - 0.055f, 0.034f, "Luigi's Mansion AR", 0xffffffff);
    for (int i = 0; i < S_COUNT + 2; i++) {
        float y = first - (float)i * rh;
        if (i == s_line) ui_box(ui, &s_board, -hw + 0.02f, y - 0.015f, hw - 0.02f, y + 0.028f, 0x265936ee);
        if (i < S_COUNT) {
            ui_text(ui, &s_board, -hw + 0.04f, y, ts, rows[i].name, 0xe8f0f2ff);
            const char *val = rows[i].o[g_set[i]].text;
            float vw = ui_text_width(val, ts);
            ui_text(ui, &s_board, hw - 0.04f - vw, y, ts, val, 0x70ff98ff);
        } else {
            const char *lbl = (i == S_COUNT) ? "Recentre view" : "Close";
            ui_text(ui, &s_board, -hw + 0.04f, y, ts, lbl, 0xffffffff);
        }
    }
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
