/* Turns headset input into what the game expects from a controller, plus turning and comfort. */
#include "vr.h"

#define STAND_EYES 1.62f    /* the game's own eye height above the floor, estimated from its standing and crouching camera */
#define STICK_RANGE 100

float g_turn, g_vignette;
static VrInput in;
static u32 now;
static Centre centre;
static int turned, flicked, menu_held;

int play_hand(void) { return settings_value(S_HAND); }

static void rotate_y(const float *v, float a, float *o) {
    float c = cosf(a), s = sinf(a), x = v[0], z = v[2];
    o[0] = x * c - z * s; o[1] = v[1]; o[2] = x * s + z * c;
}

Pose play_tracked(const Centre *c, const Pose *raw) {
    Pose o;
    float p[3] = { raw->p[0] - c->p[0], raw->p[1] - c->p[1], raw->p[2] - c->p[2] };
    rotate_y(p, -c->yaw, o.p);
    for (int i = 0; i < 3; i++) rotate_y(raw->m[i], -c->yaw, o.m[i]);
    return o;
}

Centre play_centre(void) {
    Centre c = centre;
    if (settings_value(S_POSTURE)) c.p[1] = STAND_EYES;
    c.p[1] -= (float)settings_value(S_HEIGHT) / 100;
    return c;
}

void play_track(void) {
    int w = play_hand(), o = !w;
    u32 high[2] = { T_Y, T_B };
    platform_input(&in, now);
    if (in.recentre) play_recentre();
    Centre c = play_centre();
    g_vrs.head = play_tracked(&c, &in.head);
    g_vrs.hand = play_tracked(&c, &in.hand[w]);
    g_vrs.off = play_tracked(&c, &in.hand[o]);
    g_vrs.grip = in.squeeze[w]; g_vrs.off_grip = in.squeeze[o];
    g_vrs.trig = in.trigger[w]; g_vrs.off_trig = in.trigger[o];
    g_vrs.drop_btn = (in.buttons & high[w]) != 0;
}

void play_recentre(void) {
    memcpy(centre.p, in.head.p, sizeof centre.p);
    centre.yaw = atan2f(in.head.m[0][2], in.head.m[0][0]);
}

static u8 axis(float v) { v = v < -1 ? -1 : v > 1 ? 1 : v; return (u8)(128 + (int)lrintf(v * STICK_RANGE)); }

static void turn(float x) {
    int kind = settings_value(S_TURN);
    if (fabsf(x) < 0.4f) turned = 0;
    if (kind == 0 && fabsf(x) > 0.7f && !turned) { turned = 1; g_turn += copysignf((float)settings_value(S_ANGLE), x) * (float)M_PI / 180; }
    if (kind == 1 && fabsf(x) > 0.15f) g_turn += x * (float)settings_value(S_SPEED) / 60 * (float)M_PI / 180;
}

/* The weapon hand fires, turns, changes weapon, jumps and reloads; the other walks, uses, crouches and changes fire mode.
   controls[] in settings.c tells the player the same. While the grip page is open the other hand works that instead. */
static void play(Pad *p) {
    int w = play_hand(), o = !w;
    u32 low[2] = { T_X, T_A }, high[2] = { T_Y, T_B };
    static int was_off_stick;
    int busy = g_settings_open == PAGE_GRIP;
    int off_stick = !busy && (in.buttons & (T_STICK0 | T_STICK1)) == (u32)(T_STICK0 << o);
    if (off_stick && !was_off_stick) hands_gadget_toggle();
    was_off_stick = off_stick;
    int gpick = !busy && hands_gadget_open();
    if (gpick) hands_gadget_input(&in);
    float x = busy || gpick ? 0 : in.stick[o][0], y = busy || gpick ? 0 : in.stick[o][1];
    if (settings_value(S_MOVE)) {
        const Pose *h = &in.hand[o];
        float d = atan2f(-h->m[2][0], h->m[2][2]) - atan2f(in.head.m[0][2], in.head.m[0][0]);
        float a = x * cosf(d) + y * sinf(d);
        y = y * cosf(d) - x * sinf(d); x = a;
    }
    int dual = hands_dual(), wlaser = hands_watch_laser();
    p->sx = axis(x); p->sy = axis(y);
    int at_watch = hands_at_watch();
    if (!gpick && (((!at_watch && in.trigger[w] > 0.5f) || hands_throw_fire()) || ((dual || wlaser) && !busy && in.trigger[o] > 0.5f))) { p->buttons |= 0x20; p->r = 255; }
    if (!gpick && in.squeeze[w] > 0.5f && !hands_has_scope()) { p->buttons |= 0x40; p->l = 255; }
    if (!busy && !gpick && ((dual || wlaser) ? in.squeeze[o] > 0.5f : in.trigger[o] > 0.5f)) p->buttons |= 0x100;
    if (!gpick && (in.buttons & low[w])) p->buttons |= 0x800;
    if (!gpick && (in.buttons & high[w]) && !hands_manual_reload()) p->buttons |= 0x100;
    if (!gpick && (in.buttons & low[o]) && !busy) p->buttons |= 0x400;
    if (!gpick && (in.buttons & high[o]) && !busy) p->buttons |= 0x200;
    if (!gpick && (in.buttons & (T_STICK0 | T_STICK1)) == (u32)(T_STICK0 << w)) p->buttons |= 0x10;
    float up = in.stick[w][1], side = in.stick[w][0];
    if (!gpick && hands_scoping() && fabsf(up) > 0.25f && fabsf(up) > fabsf(side)) {
        hands_scope_zoom(up);
    } else if (!gpick && hands_camera_viewfinder() && fabsf(up) > 0.25f && fabsf(up) > fabsf(side)) {
        p->buttons |= (u16)(up > 0 ? 8 : 4);
    } else if (!gpick && fabsf(up) > 0.7f && fabsf(up) > fabsf(side)) {
        if (!flicked) flicked = in.squeeze[o] > 0.5f && !g_steady ? (up > 0 ? 8 : 4) : (up > 0 ? 2 : 1);
        p->buttons |= (u16)flicked;
    } else if (!gpick) { if (fabsf(up) < 0.4f) flicked = 0; turn(side); }

    float motion = fminf(1, hypotf(x, y)), spin = settings_value(S_TURN) == 1 && fabsf(side) > 0.15f ? fabsf(side) : 0;
    float want = fmaxf(motion, spin) * (float)settings_value(S_VIGNETTE) / 100;
    g_vignette += (want - g_vignette) * 0.12f;
}

/* Driving and rail-shooter levels (driving.elf): map Quest Touch directly to the GameCube controller. */
static void drive(Pad *p) {
    p->sx = axis(in.stick[0][0]); p->sy = axis(in.stick[0][1]);
    p->cx = axis(in.stick[1][0]); p->cy = axis(in.stick[1][1]);
    p->r = (u8)lrintf(fminf(1, fmaxf(0, in.trigger[1])) * 255);
    p->l = (u8)lrintf(fminf(1, fmaxf(0, in.trigger[0])) * 255);
    if (in.trigger[1] > 0.5f) p->buttons |= 0x20;
    if (in.trigger[0] > 0.5f) p->buttons |= 0x40;
    if (in.buttons & T_A) p->buttons |= 0x100;
    if (in.buttons & T_B) p->buttons |= 0x200;
    if (in.buttons & T_X) p->buttons |= 0x400;
    if (in.buttons & T_Y) p->buttons |= 0x800;
    if (in.squeeze[1] > 0.5f) p->buttons |= 0x10;
    if (in.squeeze[0] > 0.5f) p->buttons |= 0x400;
    if (in.buttons & T_STICK0) p->buttons |= 8;
    if (in.buttons & T_STICK1) p->buttons |= 4;
    g_vignette *= 0.8f;
}

/* Guided missiles (AT-420 Sentinel), remote cameras, and cutscenes on the floating VR spy monitor. */
static void remote_cam(Pad *p) {
    int w = play_hand(), o = !w;
    p->sx = axis(in.stick[o][0]); p->sy = axis(in.stick[o][1]);
    p->cx = axis(in.stick[w][0]); p->cy = axis(in.stick[w][1]);
    if (in.trigger[w] > 0.5f) { p->buttons |= 0x20; p->r = 255; }
    if (in.trigger[o] > 0.5f) { p->buttons |= 0x40; p->l = 255; }
    if (in.buttons & (T_A | T_X)) p->buttons |= 0x100;
    if (in.buttons & (T_B | T_Y)) p->buttons |= 0x200;
    g_vignette *= 0.8f;
}

/* Menus and films: either stick or either hand works. */
static void menu(Pad *p) {
    for (int h = 0; h < 2; h++) {
        if (in.stick[h][0] < -0.6f) p->buttons |= 1;
        if (in.stick[h][0] > 0.6f) p->buttons |= 2;
        if (in.stick[h][1] < -0.6f) p->buttons |= 4;
        if (in.stick[h][1] > 0.6f) p->buttons |= 8;
        if (in.trigger[h] > 0.5f) p->buttons |= 0x100;
    }
    if (in.buttons & (T_A | T_X)) p->buttons |= 0x100;
    if (in.buttons & (T_B | T_Y)) p->buttons |= 0x200;
    g_vignette *= 0.8f;
}

/* A short press of the menu button is the game's Start. A long one, or both sticks pressed in, opens the settings panel. */
void play_pad(Pad *p, u32 field) {
    static int start, was_playing, both;
    now = field;
    play_track();
    int sticks = (in.buttons & (T_STICK0 | T_STICK1)) == (T_STICK0 | T_STICK1), toggle = sticks && !both;
    both = sticks;
    if (in.buttons & T_MENU) { if (++menu_held == 36) toggle = 1; }
    else { if (menu_held && menu_held < 36) { if (g_settings_open) toggle = 1; else start = 8; } menu_held = 0; }
    int was_open = g_settings_open;
    if (toggle) settings_open(g_settings_open ? PAGE_CLOSED : PAGE_MAIN);
    if (g_settings_open) settings_input(&in);
    int stops = g_settings_open && g_settings_open != PAGE_GRIP, stopped = was_open && was_open != PAGE_GRIP;
    if (stops && !stopped) { was_playing = vr_playing(); if (was_playing) start = 8; }
    if (!stops && stopped && was_playing) { was_playing = 0; start = 8; }
    if (start) { start--; p->buttons |= 0x1000; }
    else if (!stops) { if (g_driving || settings_value(S_VIEW) == VIEW_SCREEN) drive(p); else if (vr_playing()) play(p); else if (vr_cutscene()) remote_cam(p); else menu(p); }
    else g_vignette *= 0.8f;
}
