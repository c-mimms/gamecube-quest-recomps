/* The VR settings panel: a board floating in front of the player, worked by pointing or with a stick. */
#include "list.h"
#include "font.h"

typedef struct { const char *name; struct { const char *text; int value; } o[6]; } Row;
static const Row rows[S_COUNT] = {
    { "Turning", { { "Quick turn", 0 }, { "Smooth", 1 }, { "Body only", 2 } } },
    { "Quick turn angle", { { "15 degrees", 15 }, { "30 degrees", 30 }, { "45 degrees", 45 }, { "90 degrees", 90 } } },
    { "Smooth turn speed", { { "Slow", 60 }, { "Medium", 110 }, { "Fast", 180 } } },
    { "Walk towards", { { "Where I look", 0 }, { "Where my hand points", 1 } } },
    { "Darken edges while moving", { { "Off", 0 }, { "Light", 40 }, { "Medium", 70 }, { "Strong", 100 } } },
    { "Posture", { { "Seated", 0 }, { "Standing", 1 } } },
    { "Height", { { "Normal", 0 }, { "+10 cm", 10 }, { "+20 cm", 20 }, { "-20 cm", -20 }, { "-10 cm", -10 } } },
    { "Weapon hand", { { "Right", 1 }, { "Left", 0 } } },
    { "Two hands on long guns", { { "Grip to hold", STEADY_GRIP }, { "When hand is near", STEADY_NEAR }, { "Off", STEADY_OFF } } },
    { "Aiming dot", { { "Off", DOT_OFF }, { "While aiming", DOT_AIMING }, { "On", DOT_ON } } },
    { "Reload", { { "Manual", RELOAD_MANUAL }, { "Button", RELOAD_BUTTON } } },
    { "In-game HUD", { { "Watch only", HUD_WATCH }, { "Watch and 2D", HUD_BOTH } } },
    { "View mode", { { "Stereo VR", VIEW_STEREO }, { "Floating screen", VIEW_SCREEN } } },
};
enum { ADJUST = S_COUNT, CONTROLS, RECENTRE, CLOSE, MAIN_LINES };
static const char *const actions[] = { "Adjust how I hold the gun", "Show the controls", "Recentre view", "Back to the game" };

enum { G_SCOPE = 6, G_RESET, G_DONE, GRIP_LINES };
static const char *const grip_rows[] = { "Right or left", "Up or down", "Forward or back", "Tilt up or down", "Turn right or left", "Roll", "Applies to", "Reset these to zero", "Done" };
static int whole;               /* the grip page changes every weapon rather than the one held */

static const char *const controls[][2] = {
    { "WEAPON HAND", 0 },
    { "Trigger", "Fire" },
    { "Grip", "Aim mode and scope lens" },
    { "Stick left or right", "Turn" },
    { "Stick up or down", "Change weapon, or zoom scope" },
    { "Lower button (A)", "Jump" },
    { "Upper button (B)", "Drop clip or reload" },
    { "Press the stick", "Vision glasses" },
    { "Trigger at watch button", "Toggle wrist Q-Laser" },
    { "OTHER HAND", 0 },
    { "Stick", "Walk" },
    { "Press the stick", "Open gadget picker" },
    { "Trigger", "Use, left pistol, or wrist laser" },
    { "Grip at hip, then gun", "Load fresh clip" },
    { "Grip near a long gun", "Hold with both hands" },
    { "Lower button (X)", "Crouch" },
    { "Upper button (Y)", "Silencer or fire mode" },
    { "Menu, short press", "Pause" },
    { "Menu, long press, or both sticks", "VR settings" },
};
#define CONTROL_LINES ((int)(sizeof controls / sizeof *controls))
int g_set[S_COUNT] = { [S_ANGLE] = 2, [S_SPEED] = 1, [S_VIGNETTE] = 2 };
int g_settings_open;
static Pose board, pointer;
static int line, pulled, hit;
static u32 repeat;
static float hit_at[2];

#define HALF_W 0.62f
#define ROW_H 0.066f
#define TEXT 0.034f
#define TOP 0.47f
#define FIRST (TOP - 0.15f)

static int lines(void) { return g_settings_open == PAGE_GRIP ? GRIP_LINES : g_settings_open == PAGE_CONTROLS ? CONTROL_LINES : MAIN_LINES; }
static float bottom(void) { return FIRST - (float)lines() * ROW_H; }

int settings_value(int s) { return rows[s].o[g_set[s]].value; }
static int options(int s) { int n = 0; while (n < 6 && rows[s].o[n].text) n++; return n; }

static FILE *file(const char *name, const char *mode) {
    char p[600]; const char *d = getenv("NF_SAVE_DIR");
    snprintf(p, sizeof p, "%s/%s", d ? d : "build", name);
    FILE *f = fopen(p, mode);
    if (!f && *mode == 'w') perror(p);
    return f;
}
void settings_load(void) {
    FILE *f = file("vr-settings.txt", "r"); int s, v[6];
    if (f) {
        while (fscanf(f, "%d %d", &s, v) == 2) if (s >= 0 && s < S_COUNT && v[0] >= 0 && v[0] < options(s)) g_set[s] = v[0];
        fclose(f);
    }
    f = file("vr-grips.txt", "r");
    if (!f) return;
    while (fscanf(f, "%d %d %d %d %d %d %d", &s, v, v + 1, v + 2, v + 3, v + 4, v + 5) == 7) if (s >= 0 && s <= GRIP_ALL) for (int i = 0; i < 6; i++) g_grip[s][i] = (short)v[i];
    fclose(f);
}
static void save(void) {
    FILE *f = file("vr-settings.txt", "w");
    if (!f) return;
    for (int s = 0; s < S_COUNT; s++) fprintf(f, "%d %d\n", s, g_set[s]);
    fclose(f);
}
static void save_grips(void) {
    static const short none[6];
    FILE *f = file("vr-grips.txt", "w");
    if (!f) return;
    for (int w = 0; w <= GRIP_ALL; w++) {
        const short *g = g_grip[w];
        if (memcmp(g, none, sizeof none)) fprintf(f, "%d %d %d %d %d %d %d\n", w, g[0], g[1], g[2], g[3], g[4], g[5]);
    }
    fclose(f);
}

/* In front of the player, or well to the other hand's side while the gun has to stay in view. */
static void place(void) {
    float a = atan2f(-g_vrs.head.m[0][2], g_vrs.head.m[0][0]);
    if (g_settings_open == PAGE_GRIP) a += play_hand() ? 0.45f : -0.45f;
    float x = cosf(a), z = -sinf(a);
    board = (Pose){ { g_vrs.head.p[0] + z * 1.2f, g_vrs.head.p[1] - 0.05f, g_vrs.head.p[2] - x * 1.2f }, { { x, 0, z }, { 0, 1, 0 }, { -z, 0, x } } };
}

void settings_open(int page) {
    g_settings_open = page;
    line = 0; pulled = 1; repeat = 1;
    if (page) place();
}

static void change_grip(int step) {
    short *g = g_grip[whole ? GRIP_ALL : hands_weapon()];
    if (line == G_DONE) { settings_open(PAGE_CLOSED); return; }
    if (line == G_SCOPE) { whole = !whole; return; }
    if (line == G_RESET) memset(g, 0, sizeof g_grip[0]);
    else {
        int v = g[line] + step * (line < 3 ? 5 : 1), most = line < 3 ? 300 : 90;
        g[line] = (short)(v > most ? most : v < -most ? -most : v);
    }
    save_grips();
}

static void change(int step) {
    if (g_settings_open == PAGE_GRIP) { change_grip(step); return; }
    if (g_settings_open == PAGE_CONTROLS) { settings_open(PAGE_MAIN); return; }
    if (line == CLOSE) { settings_open(PAGE_CLOSED); return; }
    if (line == ADJUST || line == CONTROLS) { settings_open(line == ADJUST ? PAGE_GRIP : PAGE_CONTROLS); return; }
    if (line == RECENTRE) { play_recentre(); play_track(); place(); return; }
    int n = options(line);
    g_set[line] = (g_set[line] + step + n) % n;
    save();
}

static void point(void) {
    pointer = g_vrs.hand;
    float from = 0, along = 0;
    for (int i = 0; i < 3; i++) { from += (pointer.p[i] - board.p[i]) * board.m[2][i]; along += pointer.m[2][i] * board.m[2][i]; }
    hit = 0;
    if (along < 0.05f || from < 0.02f) return;
    float t = from / along;
    hit_at[0] = hit_at[1] = 0;
    for (int i = 0; i < 3; i++) for (int k = 0; k < 2; k++) hit_at[k] += (pointer.p[i] - pointer.m[2][i] * t - board.p[i]) * board.m[k][i];
    hit = fabsf(hit_at[0]) < HALF_W && hit_at[1] < TOP && hit_at[1] > bottom();
}

/* Held sticks repeat, faster for the fine steps of the grip page. */
static void stick(float x, float y) {
    int fine = g_settings_open == PAGE_GRIP && line < G_SCOPE && fabsf(x) > fabsf(y);
    if (fabsf(x) < 0.4f && fabsf(y) < 0.4f) { repeat = 0; return; }
    if (fmaxf(fabsf(x), fabsf(y)) <= 0.7f) return;
    if (repeat++ && !(fine && repeat > 24 && repeat % 6 == 0)) return;
    if (fabsf(y) > fabsf(x)) line = (line + (y < 0 ? 1 : lines() - 1)) % lines();
    else if (g_settings_open == PAGE_GRIP ? line <= G_SCOPE : line < S_COUNT) change(x > 0 ? 1 : -1);
}

void settings_input(const VrInput *in) {
    static float last[2];
    int o = !play_hand();
    if (g_settings_open == PAGE_GRIP) {
        stick(in->stick[o][0], in->stick[o][1]);
        int press = in->trigger[o] > 0.5f, back = (in->buttons & (o ? T_A | T_B : T_X | T_Y)) != 0;
        if (!press && !back) pulled = 0;
        else if (!pulled) { pulled = 1; if (back) settings_open(PAGE_CLOSED); else change(1); }
        return;
    }
    point();
    if (hit && hypotf(hit_at[0] - last[0], hit_at[1] - last[1]) > 0.003f) {
        int l = (int)floorf((FIRST + ROW_H / 2 - hit_at[1]) / ROW_H);
        if (l >= 0 && l < lines()) line = l;
    }
    memcpy(last, hit_at, sizeof last);
    if (g_settings_open == PAGE_MAIN) stick(in->stick[0][0] + in->stick[1][0], in->stick[0][1] + in->stick[1][1]);
    int press = in->trigger[0] > 0.5f || in->trigger[1] > 0.5f || (in->buttons & (T_A | T_X)), back = (in->buttons & (T_B | T_Y)) != 0;
    if (!press && !back) pulled = 0;
    else if (!pulled) {
        pulled = 1;
        if (back) settings_open(g_settings_open == PAGE_MAIN ? PAGE_CLOSED : PAGE_MAIN);
        else change(hit && hit_at[0] > 0 && hit_at[0] < 0.12f ? -1 : 1);
    }
}

/* ---- drawing ---- */
static void pose_vertex(Blob *ui, const Pose *at, float x, float y, float u, float v, u32 c) {
    UiVertex *o = (UiVertex *)blob_add(ui, sizeof *o);
    for (int i = 0; i < 3; i++) o->p[i] = at->p[i] + x * at->m[0][i] + y * at->m[1][i];
    o->uv[0] = u; o->uv[1] = v;
    for (int i = 0; i < 4; i++) o->c[i] = (u8)(c >> (24 - 8 * i));
}
static void pose_quad(Blob *ui, const Pose *at, float x0, float y0, float x1, float y1, float u0, float v0, float u1, float v1, u32 c) {
    pose_vertex(ui, at, x0, y0, u0, v0, c); pose_vertex(ui, at, x1, y0, u1, v0, c); pose_vertex(ui, at, x1, y1, u1, v1, c);
    pose_vertex(ui, at, x0, y0, u0, v0, c); pose_vertex(ui, at, x1, y1, u1, v1, c); pose_vertex(ui, at, x0, y1, u0, v1, c);
}
void ui_box(Blob *ui, const Pose *at, float x0, float y0, float x1, float y1, u32 c) { pose_quad(ui, at, x0, y0, x1, y1, -1, 0, -1, 0, c); }

float ui_text_width(const char *s, float size) {
    float w = 0;
    for (; *s; s++) { unsigned char ch = (unsigned char)*s; if (ch < 32 || ch > 126) ch = ' '; w += font_glyph[ch - 32][3]; }
    return w / 64 / FONT_SIZE * size;
}
void ui_text(Blob *ui, const Pose *at, float x, float y, float size, const char *s, u32 c) {
    float k = size / FONT_SIZE;
    for (; *s; s++) {
        unsigned char ch = (unsigned char)*s;
        if (ch < 32 || ch > 126) ch = ' ';
        const unsigned short *g = font_glyph[ch - 32];
        float w = g[2], h = FONT_CELL;
        pose_quad(ui, at, x - 2 * k, y + h * k / 2, x + (w - 2) * k, y - h * k / 2, (float)g[0] / FONT_W, (float)g[1] / FONT_H, (float)(g[0] + w) / FONT_W, (float)(g[1] + FONT_CELL) / FONT_H, c);
        x += (float)g[3] / 64 * k;
    }
}

static Blob *out;
static void box(float x0, float y0, float x1, float y1, u32 c) { ui_box(out, &board, x0, y0, x1, y1, c); }
static float text_width(const char *s, float size) { return ui_text_width(s, size); }
static void text(float x, float y, float size, const char *s, u32 c) { ui_text(out, &board, x, y, size, s, c); }

static void laser(void) {
    float end[3];
    for (int i = 0; i < 3; i++) end[i] = hit ? board.p[i] + hit_at[0] * board.m[0][i] + hit_at[1] * board.m[1][i] : pointer.p[i] - 1.5f * pointer.m[2][i];
    for (int a = 0; a < 2; a++) for (int k = 0; k < 6; k++) {
        int far_end = k == 1 || k == 2 || k == 4, side = k == 2 || k == 4 || k == 5;
        UiVertex *o = (UiVertex *)blob_add(out, sizeof *o);
        for (int i = 0; i < 3; i++) o->p[i] = (far_end ? end[i] : pointer.p[i]) + (side ? 0.0015f : -0.0015f) * pointer.m[a][i];
        o->uv[0] = -1; o->uv[1] = 0;
        o->c[0] = 255; o->c[1] = 190; o->c[2] = 90; o->c[3] = far_end ? 220 : 40;
    }
    if (hit) box(hit_at[0] - 0.006f, hit_at[1] + 0.006f, hit_at[0] + 0.006f, hit_at[1] - 0.006f, 0xffd080ff);
}

static void choice(float y, const char *v) {
    float mid = (0.05f + HALF_W - 0.04f) / 2 + 0.02f;
    text(0.05f, y, TEXT, "<", 0xffc070ff);
    text(HALF_W - 0.07f, y, TEXT, ">", 0xffc070ff);
    text(mid - text_width(v, TEXT) / 2, y, TEXT, v, 0xffe0b0ff);
}

static void grip_row(int i, float y) {
    char v[32];
    int n = g_grip[whole ? GRIP_ALL : hands_weapon()][i];
    if (i < 3) snprintf(v, sizeof v, "%+.1f cm", n / 10.0); else snprintf(v, sizeof v, "%+d degrees", n);
    choice(y, v);
}

void settings_draw(Blob *ui) {
    static const char *const titles[] = { "", "VR settings", "How I hold the gun", "Controls" };
    int page = g_settings_open;
    if (!page) return;
    out = ui;
    box(-HALF_W - 0.01f, TOP + 0.01f, HALF_W + 0.01f, bottom() - 0.01f, 0xc87828ff);
    box(-HALF_W, TOP, HALF_W, bottom(), 0x14181efa);
    text(-HALF_W + 0.04f, TOP - 0.05f, 0.05f, titles[page], 0xffc070ff);
    const char *help = page == PAGE_GRIP ? "Use your other hand's stick and trigger" : page == PAGE_CONTROLS ? "Trigger goes back" : "";
    text(HALF_W - 0.04f - text_width(help, 0.028f), TOP - 0.05f, 0.028f, help, 0xb0b0b0ff);
    for (int i = 0; i < lines(); i++) {
        float y = FIRST - ROW_H * (float)i;
        if (page == PAGE_CONTROLS) {
            int heading = !controls[i][1];
            text(-HALF_W + 0.04f, y, TEXT, controls[i][0], heading ? 0xffc070ff : 0xf0f0f0ff);
            if (!heading) text(0.08f, y, TEXT, controls[i][1], 0xffe0b0ff);
            continue;
        }
        if (i == line) box(-HALF_W + 0.015f, y + ROW_H / 2 - 0.004f, HALF_W - 0.015f, y - ROW_H / 2 + 0.004f, 0x7a4418ff);
        text(-HALF_W + 0.04f, y, TEXT, page == PAGE_GRIP ? grip_rows[i] : i >= S_COUNT ? actions[i - S_COUNT] : rows[i].name, 0xf0f0f0ff);
        if (page == PAGE_MAIN) { if (i < S_COUNT) choice(y, rows[i].o[g_set[i]].text); }
        else if (i < G_SCOPE) grip_row(i, y);
        else if (i == G_SCOPE) choice(y, whole ? "Every weapon" : "This weapon");
    }
    if (page != PAGE_GRIP) laser();
}

/* A notice for when there is no game to show. Lines are separated by newlines. */
void message_draw(Blob *ui, const char *lines) {
    out = ui;
    board = (Pose){ { 0, 0, -1.2f }, { { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } } };
    box(-HALF_W, 0.3f, HALF_W, -0.3f, 0x14181eff);
    char one[128];
    for (float y = 0.22f; *lines; y -= 0.06f) {
        int n = (int)strcspn(lines, "\n");
        snprintf(one, sizeof one, "%.*s", n, lines);
        text(-HALF_W + 0.04f, y, 0.034f, one, 0xf0f0f0ff);
        lines += n + (lines[n] == '\n');
    }
}
