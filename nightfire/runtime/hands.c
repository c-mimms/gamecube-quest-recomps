/* The gun follows the controller: where it is held, where its barrel points, and where the other hand goes. */
#include "vr.h"
#include "list.h"
#include "funcs.h"

#define PLAYER_ENTITIES 0x802be87cu
#define WEAPON_TABLE 0x802b6fd4u
#define WEAPON_STRIDE 268u
#define WEAPON_DUAL 0x40000u
#define WEAPON_SHELL 0x100u
#define DUAL_ALT 2268
#define HEALTH_OFF 2072
#define ARMOR_OFF 2100
#define LAST_WEAPON 2228
#define LAST_GADGET 2230
#define RIG_TABLE 0x8024cce8u
#define SKELETON_MODEL 28
#define SKELETON_ANIMATION 36
#define SKELETON_BONES 64
#define SKELETON_FLAGS 80
#define BONES_READY 4
#define MODEL_POINTS 28
#define MODEL_PARENTS 32
#define MODEL_POINT_COUNT 43
#define MODEL_RIG 44
#define POINT_SIZE 36
#define BONE_SIZE 48
#define LEFT_ARM 1
#define LEFT_WRIST 3
#define RIGHT_ARM 19
#define RIGHT_WRIST 21
#define GUN 38              /* also how many bones a pair of empty hands has */
#define GUN_OFF 42          /* second pistol bone on dual-wielded models */
#define FISTS 1             /* weapon type */
#define LIFE_SIZE 0.47f     /* the game draws its arms and guns oversized: 0.19 m from wrist to knuckle, where a person has 0.09 m */
#define MUZZLE 0            /* number of the point at the end of the barrel */
#define MUZZLE_OFF 4        /* muzzle point on the second pistol */
#define LONG_GUN 0.18f      /* palm to muzzle, metres */
#define REACH 0.18f         /* how near the barrel the other hand must be to take hold */
#define MAG_REACH 0.16f     /* how near the grip the off hand must bring a magazine to insert it */
#define IDLE_TIME 2236      /* in the player data: steps since the player last did something */
#define RAY_LENGTH 256.0f
#define SOLID 520           /* what the game's own shots collide with */

/* Middle of the palm from the wrist bone, along the hand's left, up and forward axes. */
static const float palm[2][3] = { { -0.034f, -0.025f, 0.197f }, { 0.034f, -0.025f, 0.197f } };

int g_steady;
short g_grip[GRIP_ALL + 1][6];
static int long_gun;
static float barrel_len = 0.30f;
static float line[2][2];    /* each barrel's distance right of and above the palm (0 = weapon hand, 1 = off hand) */
static float anchor[3];     /* where the other hand took hold, seen from the gun */
static float target[2][3];
static int target_seen[2];

/* Manual reload state */
static u8 mag_out[128];
static int holding_mag, last_weapon, was_drop;
static float drop_t, snap_flash;
static Pose drop_pose[2];
static int drop_count;

/* Magnified sniper scope state */
static float scope_zoom;
static int scope_weapon = -1, scope_smooth_ok;
static Pose scope_smooth_pose;

/* HUD watch live bone pose, button tap, damage/grapple haptics, recoil, & floating gadget picker state */
static Pose live_watch;
static int live_watch_ok;
static int was_watch_tap, pending_switch, hp_init;
static float prev_hp, prev_ar, recoil[2];
static u32 grapple_tick;
static int gadget_open, gadget_count, gadget_line, gadget_moved, gadget_pulled, gadget_hit;
static int gadget_ids[12];
static u32 gadget_repeat;
static Pose gadget_board;
static float gadget_hit_at[2];

static float dot(const float *a, const float *b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }

static void cross(const float *a, const float *b, float *o) {
    o[0] = a[1] * b[2] - a[2] * b[1];
    o[1] = a[2] * b[0] - a[0] * b[2];
    o[2] = a[0] * b[1] - a[1] * b[0];
}

static void norm3(float *v) {
    float n = sqrtf(dot(v, v));
    if (n > 1e-6f) for (int i = 0; i < 3; i++) v[i] /= n;
}

/* Turns v by the shortest rotation that takes unit vector a to unit vector b. */
static void swing(const float *a, const float *b, float *v) {
    float x[3] = { a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0] }, c = dot(a, b);
    if (c < -0.99f) return;
    float k = dot(x, v) / (1 + c), w[3] = { x[1] * v[2] - x[2] * v[1], x[2] * v[0] - x[0] * v[2], x[0] * v[1] - x[1] * v[0] };
    for (int i = 0; i < 3; i++) v[i] = v[i] * c + w[i] + x[i] * k;
}

int hands_weapon(void) {
    u32 who = rd32(PLAYER_ENTITIES);
    return who ? rd8(rd32(who + 172) + 82) & 127 : 0;
}

static u32 weapon_def(int type) { return WEAPON_TABLE + WEAPON_STRIDE * (u32)type; }

int hands_dual(void) {
    int t = hands_weapon();
    return t > 0 && t < 114 && (rd32(weapon_def(t) + 104) & WEAPON_DUAL) != 0;
}

int hands_watch_laser(void) {
    int t = hands_weapon();
    return t == 78 || t == 79;
}

static int owned_laser(u32 data) {
    if (!data) return 0;
    if (rd8(data + 338 + 12 * 78)) return 78;
    if (rd8(data + 338 + 12 * 79)) return 79;
    return 0;
}

static int last_gun(u32 data) {
    if (!data) return FISTS;
    int g = (s16)rd16(data + LAST_WEAPON);
    if (g >= 1 && g <= 71 && rd8(data + 338 + 12 * (u32)g)) return g;
    for (int id = 2; id <= 71; id++) if (rd8(weapon_def(id) + 4) == 1 && rd8(data + 338 + 12 * (u32)id)) return id;
    return FISTS;
}

static float scope_max_zoom(int w) {
    if (w <= 0 || w >= 114 || w == 84 || w == 85 || w == 93 || w == 94) return 1.0f;
    float z = rdf(weapon_def(w) + 136);
    return z > 1.5f ? z : 1.0f;
}

int hands_has_scope(void) { return scope_max_zoom(hands_weapon()) > 1.5f; }

static float prev_hand_p[3];
static int prev_hand_ok, throw_pulse;

static int is_throwable(int w) {
    return (w >= 52 && w <= 54) || (w >= 58 && w <= 64);
}

int hands_throw_fire(void) {
    int w = hands_weapon();
    if (!is_throwable(w)) { throw_pulse = 0; prev_hand_ok = 0; return 0; }
    if (prev_hand_ok && g_vrs.grip > 0.5f) {
        float vx = (g_vrs.hand.p[0] - prev_hand_p[0]) * 60.0f;
        float vy = (g_vrs.hand.p[1] - prev_hand_p[1]) * 60.0f;
        float vz = (g_vrs.hand.p[2] - prev_hand_p[2]) * 60.0f;
        float fwd = -(vx * g_vrs.hand.m[2][0] + vy * g_vrs.hand.m[2][1] + vz * g_vrs.hand.m[2][2]);
        if (fwd > 1.6f && !throw_pulse) { throw_pulse = 8; platform_haptic(play_hand(), 0.55f, 45); }
    }
    memcpy(prev_hand_p, g_vrs.hand.p, sizeof prev_hand_p);
    prev_hand_ok = 1;
    if (throw_pulse > 0) { throw_pulse--; return 1; }
    return 0;
}

int hands_camera_viewfinder(void) {
    if (!vr_playing() || g_settings_open || gadget_open) return 0;
    int w = hands_weapon();
    if (w != 84 && w != 85) return 0;
    u32 who = rd32(PLAYER_ENTITIES), p = who ? rd32(who + 172) : 0;
    return p && (rd16(p + 80) & 1) != 0;
}

float hands_camera_zoom(void) {
    if (!hands_camera_viewfinder()) return 1.0f;
    u32 data = rd32(PLAYER_DATA);
    float z = data ? rdf(data + 2132) : 1.0f;
    return z < 1.0f ? 1.0f : z > 8.0f ? 8.0f : z;
}

static void scope_lens_pose(const Pose *h, Pose *out) {
    *out = *h;
    /* Sit the optical lens flush inside the sniper rifle's 3D scope eyepiece. */
    for (int i = 0; i < 3; i++)
        out->p[i] = h->p[i] + (line[0][0] - 0.005f) * h->m[0][i] + (line[0][1] + 0.045f) * h->m[1][i] + 0.020f * h->m[2][i];
}

int hands_scoping(void) {
    if (!vr_playing() || g_settings_open || gadget_open) return 0;
    int w = hands_weapon();
    float mz = scope_max_zoom(w);
    if (mz <= 1.5f) return 0;
    if (w != scope_weapon || scope_zoom < 1.5f || scope_zoom > mz) {
        scope_weapon = w;
        scope_zoom = mz > 5.0f ? 4.0f : mz;
    }
    Pose lp;
    scope_lens_pose(&g_vrs.held, &lp);
    float d[3];
    for (int i = 0; i < 3; i++) d[i] = lp.p[i] - g_vrs.head.p[i];
    return g_vrs.grip > 0.5f || g_steady || sqrtf(dot(d, d)) < 0.44f;
}

void hands_scope_zoom(float dy) {
    int w = hands_weapon();
    float mz = scope_max_zoom(w);
    if (mz <= 1.5f) return;
    if (w != scope_weapon || scope_zoom < 1.5f) { scope_weapon = w; scope_zoom = mz > 5.0f ? 4.0f : mz; }
    scope_zoom *= 1.0f + dy * 0.03f;
    if (scope_zoom < 2.0f) scope_zoom = 2.0f;
    if (scope_zoom > mz) scope_zoom = mz;
}

void hands_scope(Scope *s) {
    s->active = 0;
    if (!hands_scoping()) return;
    int w = hands_weapon();
    float mz = scope_max_zoom(w);
    if (w != scope_weapon || scope_zoom < 1.5f || scope_zoom > mz) {
        scope_weapon = w;
        scope_zoom = mz > 5.0f ? 4.0f : mz;
    }
    s->active = 1;
    scope_lens_pose(&g_vrs.held, &s->pose);
    s->zoom = scope_zoom;
    s->radius = 0.0195f;
    s->clip = barrel_len > 0.12f ? fminf(barrel_len + 0.08f, 0.55f) : 0.35f;
}

/* 3D Omega Q-Watch frame on Bond's real left wrist watch model (bone 2):
   +z points out of the watch crystal, +x toward the fingers (3 o'clock crown), +y toward the pinky/outer edge (12 o'clock). */
static void watch_pose(Pose *wp) {
    if (live_watch_ok) { *wp = live_watch; return; }
    const Pose *o = &g_vrs.off;
    float side = play_hand() ? -1.0f : 1.0f;
    float wx[3], wy[3], wz[3];
    for (int i = 0; i < 3; i++) {
        wz[i] = side * o->m[0][i];
        wx[i] = -o->m[2][i];
    }
    norm3(wz);
    cross(wz, wx, wy); norm3(wy);
    cross(wy, wz, wx);
    for (int i = 0; i < 3; i++) {
        wp->m[0][i] = wx[i]; wp->m[1][i] = wy[i]; wp->m[2][i] = wz[i];
        wp->p[i] = o->p[i] + 0.098f * o->m[2][i] + (side * 0.028f) * o->m[0][i] + 0.003f * o->m[1][i];
    }
}

static void watch_button_pos(const Pose *wp, float *out) {
    for (int i = 0; i < 3; i++) out[i] = wp->p[i] + 0.022f * wp->m[0][i];
}

int hands_at_watch(void) {
    if (!vr_playing() || g_settings_open || gadget_open || holding_mag || g_steady || snap_flash > 0 || g_vrs.off_grip >= 0.5f) return 0;
    Pose wp;
    float bp[3], dw[3];
    watch_pose(&wp);
    watch_button_pos(&wp, bp);
    for (int i = 0; i < 3; i++) dw[i] = g_vrs.hand.p[i] - bp[i];
    return sqrtf(dot(dw, dw)) < 0.11f;
}

static void watch_emitter(float *pos, float *dir) {
    Pose wp;
    watch_pose(&wp);
    /* Emit straight out the 12-o'clock front edge of the Omega watch bezel (+wp.m[1]) so checking your watch aims forward. */
    for (int i = 0; i < 3; i++) {
        pos[i] = wp.p[i] + 0.015f * wp.m[1][i] + 0.002f * wp.m[2][i];
        dir[i] = wp.m[1][i];
    }
}

static const char *gadget_name(int id) {
    switch (id) {
    case 0: return "Back to weapon";
    case 74: case 76: return "Watch Stunner";
    case 78: case 79: return "Watch Laser";
    case 80: case 81: return "Phone Grapple";
    case 82: case 83: return "Q-Virus";
    case 84: case 85: return "Lighter Camera";
    case 86: case 87: return "Q-Decryptor";
    case 88: return "Q-Claw";
    case 89: case 91: return "Pen Dart";
    default: return "Gadget";
    }
}

static void gadget_place(void) {
    Pose wp;
    watch_pose(&wp);
    float to[3];
    for (int i = 0; i < 3; i++) to[i] = g_vrs.head.p[i] - wp.p[i];
    float yaw = atan2f(to[0], to[2]);
    float x = cosf(yaw), z = -sinf(yaw);
    gadget_board = (Pose){
        { wp.p[0] + 0.03f * to[0], wp.p[1] + 0.14f, wp.p[2] + 0.03f * to[2] },
        { { x, 0, z }, { 0, 1, 0 }, { -z, 0, x } }
    };
}

int hands_gadget_open(void) { return gadget_open; }

void hands_gadget_toggle(void) {
    u32 data = rd32(PLAYER_DATA);
    if (gadget_open) {
        if (gadget_moved && gadget_line >= 0 && gadget_line < gadget_count) {
            int id = gadget_ids[gadget_line];
            pending_switch = id ? id : last_gun(data);
        }
        gadget_open = 0;
        return;
    }
    if (!data || !vr_playing() || g_settings_open) return;
    int cur = hands_weapon();
    gadget_count = 0;
    for (int id = 74; id <= 92 && gadget_count < 11; id++) {
        if (rd8(weapon_def(id) + 4) == 1 && rd8(data + 338 + 12 * (u32)id)) gadget_ids[gadget_count++] = id;
    }
    if (cur >= 74 && gadget_count < 12) gadget_ids[gadget_count++] = 0;
    if (!gadget_count) return;
    gadget_line = 0;
    for (int i = 0; i < gadget_count; i++) if (gadget_ids[i] == cur) gadget_line = i;
    gadget_open = 1;
    gadget_moved = 0;
    gadget_pulled = 1;
    gadget_repeat = 1;
    gadget_place();
}

#define GPICK_HW 0.17f
#define GPICK_RH 0.044f
#define GPICK_TOP 0.14f

void hands_gadget_input(const VrInput *in) {
    static float last[2];
    if (!gadget_open || !gadget_count) return;
    int w = play_hand(), o = !w;
    float first = GPICK_TOP - 0.062f, bot = first - (float)gadget_count * GPICK_RH;

    /* Weapon-hand pointer hit test on the floating gadget panel. */
    const Pose *pt = &g_vrs.hand;
    float from = 0, along = 0;
    for (int i = 0; i < 3; i++) {
        from += (pt->p[i] - gadget_board.p[i]) * gadget_board.m[2][i];
        along += pt->m[2][i] * gadget_board.m[2][i];
    }
    gadget_hit = 0;
    if (along > 0.05f && from > 0.02f) {
        float t = from / along;
        gadget_hit_at[0] = gadget_hit_at[1] = 0;
        for (int i = 0; i < 3; i++) for (int k = 0; k < 2; k++)
            gadget_hit_at[k] += (pt->p[i] - pt->m[2][i] * t - gadget_board.p[i]) * gadget_board.m[k][i];
        gadget_hit = fabsf(gadget_hit_at[0]) < GPICK_HW && gadget_hit_at[1] < GPICK_TOP && gadget_hit_at[1] > bot;
    }
    if (gadget_hit && hypotf(gadget_hit_at[0] - last[0], gadget_hit_at[1] - last[1]) > 0.002f) {
        int l = (int)floorf((first + GPICK_RH / 2 - gadget_hit_at[1]) / GPICK_RH);
        if (l >= 0 && l < gadget_count) {
            if (l != gadget_line) platform_haptic(w, 0.18f, 16);
            gadget_line = l; gadget_moved = 1;
        }
    }
    memcpy(last, gadget_hit_at, sizeof last);

    /* Stick up/down navigation (either stick works). */
    float sy = fabsf(in->stick[o][1]) > fabsf(in->stick[w][1]) ? in->stick[o][1] : in->stick[w][1];
    if (fabsf(sy) < 0.4f) gadget_repeat = 0;
    else if (fabsf(sy) > 0.7f && !gadget_repeat++) {
        gadget_line = (gadget_line + (sy < 0 ? 1 : gadget_count - 1)) % gadget_count;
        gadget_moved = 1;
        platform_haptic(w, 0.18f, 16);
    }

    int confirm = in->trigger[w] > 0.5f || in->trigger[o] > 0.5f || (in->buttons & (T_A | T_X));
    int cancel = (in->buttons & (T_B | T_Y)) != 0;
    if (!confirm && !cancel) gadget_pulled = 0;
    else if (!gadget_pulled) {
        gadget_pulled = 1;
        if (!cancel && gadget_line >= 0 && gadget_line < gadget_count) {
            int id = gadget_ids[gadget_line];
            pending_switch = id ? id : last_gun(rd32(PLAYER_DATA));
            platform_haptic(0, 0.35f, 28); platform_haptic(1, 0.35f, 28);
        }
        gadget_open = 0;
    }
}

static int ammo_slot(int type) {
    u32 d = weapon_def(type);
    if (!rd8(d + 5)) return type;
    int b = (s16)rd16(d + 2);
    return b > 0 && b < 114 && rd8(d + 144) == rd8(weapon_def(b) + 144) ? b : type;
}

static int reloadable(int type) {
    if (type <= 0 || type >= 114) return 0;
    u32 d = weapon_def(type);
    return rd8(d + 144) > 0 && (s16)rd16(d + 146) > 1 && rd32(d + 164) != 0 && !(rd32(d + 104) & WEAPON_SHELL);
}

int hands_manual_reload(void) {
    return settings_value(S_RELOAD) == RELOAD_MANUAL && reloadable(hands_weapon());
}

int hands_has_reserve(u32 data) {
    int t = hands_weapon();
    if (t <= 0 || t >= 114 || !data) return 0;
    int ammo = rd8(weapon_def(t) + 144);
    return ammo > 0 && (s16)rd16(data + 264 + 2 * (u32)ammo) > 0;
}

/* Magazine bone index on models whose magazine is a separate bone. */
static int mag_bone(int type, int off) {
    if (type >= 2 && type <= 5) return off ? 0 : 42;    /* P99 / golden P99 */
    if (type >= 6 && type <= 9) return off ? 0 : 42;    /* PP7 / Walther */
    if (type >= 10 && type <= 13) return off ? 45 : 41; /* Kowloon Type 40 single / dual */
    if (type >= 14 && type <= 15) return off ? 0 : 42;  /* Raptor */
    return 0;
}

static void adjust(Pose *p, const short *g, int mirror) {
    Pose turn, was = *p;
    char s[64];
    int m = mirror ? -1 : 1;
    snprintf(s, sizeof s, "%d:%d:%d:0:0:0", -g[4] * m, g[3], g[5] * m);
    pose_from_text(&turn, s);
    for (int r = 0; r < 3; r++) for (int i = 0; i < 3; i++) p->m[r][i] = turn.m[r][0] * was.m[0][i] + turn.m[r][1] * was.m[1][i] + turn.m[r][2] * was.m[2][i];
    for (int i = 0; i < 3; i++) p->p[i] += ((float)(g[0] * m) * was.m[0][i] + (float)g[1] * was.m[1][i] - (float)g[2] * was.m[2][i]) / 1000;
}

/* A long gun held by both hands points along the line between them. Taking hold does not move it. */
static void steady(Pose *h) {
    float to[3], at[3], from[3] = { 0 };
    for (int i = 0; i < 3; i++) to[i] = g_vrs.off.p[i] - h->p[i];
    for (int k = 0; k < 3; k++) at[k] = dot(to, h->m[k]);
    int mode = settings_value(S_STEADY), gripped = g_vrs.off_grip > 0.5f;
    float ahead = -at[2], aside = hypotf(at[0] - line[0][0], at[1] - line[0][1]), far_from = sqrtf(dot(to, to));
    if (!long_gun || holding_mag || hands_dual() || mode == STEADY_OFF) g_steady = 0;
    else if (g_steady) g_steady = far_from > 0.05f && far_from < 0.9f && ahead > 0.5f * far_from && (mode == STEADY_NEAR || gripped);
    else {
        static int was;
        g_steady = ahead > 0.06f && ahead < 0.7f && aside < REACH && (mode == STEADY_NEAR || (gripped && !was));
        was = gripped;
        if (g_steady) memcpy(anchor, at, sizeof anchor);
    }
    if (!g_steady) return;
    for (int k = 0; k < 3; k++) for (int i = 0; i < 3; i++) from[i] += anchor[k] * h->m[k][i];
    float n = sqrtf(dot(from, from));
    for (int i = 0; i < 3; i++) { from[i] /= n; to[i] /= far_from; }
    for (int k = 0; k < 3; k++) swing(from, to, h->m[k]);
}

void hands_recoil(int off, float amount) {
    int s = off ? 1 : 0;
    recoil[s] += amount;
    if (recoil[s] > 1.2f) recoil[s] = 1.2f;
}

static void apply_recoil(Pose *p, float r, int damp) {
    if (r < 0.005f) return;
    float kick = r * (damp ? 0.012f : 0.022f), ang = r * (damp ? 0.065f : 0.135f);
    float c = cosf(ang), s = sinf(ang);
    for (int i = 0; i < 3; i++) {
        p->p[i] += kick * p->m[2][i];
        float y = p->m[1][i], z = p->m[2][i];
        p->m[1][i] = y * c + z * s;
        p->m[2][i] = z * c - y * s;
    }
}

void hands_track(void) {
    int w = hands_weapon();
    Pose h = g_vrs.hand, o = g_vrs.off;
    adjust(&h, g_grip[GRIP_ALL], 0);
    adjust(&h, g_grip[w], 0);
    steady(&h);
    /* Stabilize controller micro-jitter while looking through a magnified scope. */
    int scoped = scope_max_zoom(w) > 1.5f && (g_vrs.grip > 0.5f || g_steady);
    if (scoped) {
        float dp[3];
        for (int i = 0; i < 3; i++) dp[i] = h.p[i] - scope_smooth_pose.p[i];
        if (!scope_smooth_ok || sqrtf(dot(dp, dp)) > 0.15f) {
            scope_smooth_pose = h;
            scope_smooth_ok = 1;
        } else {
            float a = scope_zoom >= 6.0f ? 0.24f : 0.38f;
            for (int i = 0; i < 3; i++) scope_smooth_pose.p[i] += (h.p[i] - scope_smooth_pose.p[i]) * a;
            for (int r = 0; r < 3; r++) for (int i = 0; i < 3; i++)
                scope_smooth_pose.m[r][i] += (h.m[r][i] - scope_smooth_pose.m[r][i]) * a;
            norm3(scope_smooth_pose.m[2]);
            cross(scope_smooth_pose.m[1], scope_smooth_pose.m[2], scope_smooth_pose.m[0]);
            norm3(scope_smooth_pose.m[0]);
            cross(scope_smooth_pose.m[2], scope_smooth_pose.m[0], scope_smooth_pose.m[1]);
        }
        h = scope_smooth_pose;
    } else scope_smooth_ok = 0;
    for (int s = 0; s < 2; s++) { recoil[s] *= 0.80f; if (recoil[s] < 0.005f) recoil[s] = 0; }
    apply_recoil(&h, recoil[0], scoped || g_steady);
    g_vrs.held = h;
    adjust(&o, g_grip[GRIP_ALL], 1);
    adjust(&o, g_grip[w], 1);
    apply_recoil(&o, recoil[1], 0);
    g_vrs.off_held = o;
}

void hands_barrel(int off, float *from, float *along) {
    float p[3], d[3];
    if (!off && hands_watch_laser()) {
        watch_emitter(p, d);
    } else {
        const Pose *h = off ? &g_vrs.off_held : &g_vrs.held;
        const float *l = line[off ? 1 : 0];
        for (int i = 0; i < 3; i++) { p[i] = h->p[i] + l[0] * h->m[0][i] + l[1] * h->m[1][i]; d[i] = -h->m[2][i]; }
    }
    vr_to_world(p, from);
    for (int i = 0; i < 3; i++) from[i] += g_base_p[i];
    vr_to_world(d, along);
}

/* Chooses which pistol fires next when dual-wielding, right before FireAnim flips DUAL_ALT. */
void hands_select_barrel(u32 data) {
    if (!hands_dual()) return;
    int w = g_vrs.trig > 0.5f, o = g_vrs.off_trig > 0.5f;
    if (w && !o) wr8(data + DUAL_ALT, 0);
    else if (o && !w) wr8(data + DUAL_ALT, 1);
}

static int in_pouch(const Pose *p) {
    float dx = p->p[0] - g_vrs.head.p[0], dz = p->p[2] - g_vrs.head.p[2];
    return p->p[1] < g_vrs.head.p[1] - 0.40f && hypotf(dx, dz) < 0.55f;
}

static void magwell_pos(const Pose *h, float *out) {
    float fwd = long_gun ? 0.12f : 0.0f;
    for (int i = 0; i < 3; i++) out[i] = h->p[i] - 0.04f * h->m[1][i] - fwd * h->m[2][i];
}

void hands_step(const Cpu *now, u32 who) {
    u32 data = rd32(PLAYER_DATA);
    int t = hands_weapon();
    if (drop_t > 0) { drop_t += 1.0f / 60.0f; if (drop_t > 0.45f) drop_t = 0; }
    if (snap_flash > 0) { snap_flash -= 1.0f / 60.0f; if (snap_flash < 0) snap_flash = 0; }
    if (t != last_weapon) { holding_mag = 0; drop_t = 0; recoil[0] = recoil[1] = 0; last_weapon = t; }

    /* Damage hit and active Q-Grapple zip haptics. */
    if (data) {
        float hp = rdf(data + HEALTH_OFF), ar = rdf(data + ARMOR_OFF);
        if (hp_init && (hp + ar) < (prev_hp + prev_ar) - 0.5f) {
            platform_haptic(0, 0.85f, 120);
            platform_haptic(1, 0.85f, 120);
        }
        prev_hp = hp; prev_ar = ar; hp_init = 1;
        if (rd8(data + 260) && (++grapple_tick % 3 == 0)) platform_haptic(play_hand(), 0.25f, 35);
    }

    /* Pressing the side button on the off-hand Omega Q-Watch with the right hand toggles the wrist Q-Laser.
       Requires clicking the trigger at the watch side button (or tapping directly while unarmed with Fists) so gun handling never misfires it. */
    if (holding_mag || g_steady || snap_flash > 0) was_watch_tap = 1;
    else if (data && !g_settings_open && !gadget_open && g_vrs.off_grip < 0.5f) {
        int near_btn = hands_at_watch();
        int press = near_btn && (g_vrs.trig > 0.5f || t == FISTS);
        if (press && !was_watch_tap) {
            was_watch_tap = 1;
            int lid = owned_laser(data);
            if (lid) {
                pending_switch = hands_watch_laser() ? last_gun(data) : lid;
                platform_haptic(0, 0.45f, 32); platform_haptic(1, 0.45f, 32);
            }
        } else if (!press) was_watch_tap = 0;
    }

    /* Apply queued weapon/gadget switch safely through the game's own switch slot. */
    if (data && pending_switch > 0) {
        u32 p = rd32(who + 172);
        if (p && !(rd16(p + 80) & 1)) {
            int cur = rd8(p + 82) & 127;
            if (cur != pending_switch) {
                if (cur >= 1 && cur <= 71) wr16(data + LAST_WEAPON, (u16)cur);
                else if (cur >= 74 && cur <= 92) wr16(data + LAST_GADGET, (u16)cur);
                wr8(p + 83, (u8)pending_switch);
            }
            pending_switch = 0;
        }
    }

    if (!data || !hands_manual_reload()) { holding_mag = 0; was_drop = g_vrs.drop_btn; return; }

    int slot = ammo_slot(t), ammo = rd8(weapon_def(t) + 144);
    u32 clip_a = data + 336 + 12 * (u32)slot, res_a = data + 264 + 2 * (u32)ammo;
    int clip = (s16)rd16(clip_a), reserve = (s16)rd16(res_a);
    if (clip > 0) mag_out[slot] = 0;

    int drop_edge = g_vrs.drop_btn && !was_drop;
    was_drop = g_vrs.drop_btn;
    if (drop_edge && !mag_out[slot]) {
        if (clip > 0) {
            int sum = reserve + clip;
            if (sum > 999) sum = 999;
            wr16(res_a, (u16)sum);
            wr16(clip_a, 0);
            reserve = sum;
            clip = 0;
        }
        mag_out[slot] = 1;
        drop_t = 0.001f;
        drop_pose[0] = g_vrs.held;
        drop_pose[1] = g_vrs.off_held;
        drop_count = hands_dual() ? 2 : 1;
        platform_haptic(play_hand(), 0.35f, 35);
    }

    int insert = 0;
    if (hands_dual()) {
        holding_mag = 0;
        if (mag_out[slot] && reserve > 0 && (in_pouch(&g_vrs.held) || in_pouch(&g_vrs.off_held))) insert = 1;
    } else {
        int gripped = g_vrs.off_grip > 0.5f;
        if (!holding_mag && gripped && !g_steady && reserve > 0 && in_pouch(&g_vrs.off)) {
            holding_mag = 1;
            platform_haptic(!play_hand(), 0.30f, 30);
        }
        if (holding_mag && !gripped) holding_mag = 0;
        if (holding_mag && mag_out[slot] && reserve > 0) {
            float mw[3], d[3];
            magwell_pos(&g_vrs.held, mw);
            for (int i = 0; i < 3; i++) d[i] = g_vrs.off.p[i] - mw[i];
            if (sqrtf(dot(d, d)) < MAG_REACH) insert = 1;
        }
    }

    if (insert) {
        Cpu c = *now;
        c.r[1] -= 64;
        c.r[3] = who; c.r[4] = 0;
        o_800ef930(&c);
        mag_out[slot] = 0;
        holding_mag = 0;
        drop_t = 0;
        snap_flash = 0.25f;
        platform_haptic(0, 0.65f, 55); platform_haptic(1, 0.65f, 55);
    }
}

/* A controller pose as a hand bone's left, up and forward axes in the world. */
static void frame(const Pose *p, float m[3][3], float *at) {
    float left[3], ahead[3];
    for (int i = 0; i < 3; i++) { left[i] = -p->m[0][i]; ahead[i] = -p->m[2][i]; }
    vr_to_world(left, m[0]); vr_to_world(p->m[1], m[1]); vr_to_world(ahead, m[2]);
    vr_to_world(p->p, at);
    for (int i = 0; i < 3; i++) at[i] += g_base_p[i];
}

typedef struct { float m[3][3], p[3]; } Bone;
static void bone_read(u32 a, Bone *b) { for (u32 r = 0; r < 3; r++) rdv(a + 12 * r, b->m[r]); rdv(a + 36, b->p); }

static void combine(const float *v, const float m[3][3], float *o) {
    for (int i = 0; i < 3; i++) o[i] = v[0] * m[0][i] + v[1] * m[1][i] + v[2] * m[2][i];
}

/* Moves bones, resized by `size`, so that the frame `was` (axes, and a point fixed to it) lands on `now`. */
static void carry(u32 bones, const u8 *which, u32 count, const Bone *was, const Bone *now, float size) {
    for (u32 b = 0; b < count; b++) if (which[b]) for (u32 r = 0; r < 4; r++) {
        float v[3], in[3], out[3];
        rdv(bones + BONE_SIZE * b + 12 * r, v);
        for (int i = 0; i < 3 && r == 3; i++) v[i] -= was->p[i];
        for (int k = 0; k < 3; k++) in[k] = dot(v, was->m[k]) * size;
        combine(in, now->m, out);
        for (int i = 0; i < 3 && r == 3; i++) out[i] += now->p[i];
        wrv(bones + BONE_SIZE * b + 12 * r, out);
    }
}

/* Reloading, fitting a silencer and working a pump are long animations with sounds in them; the off hand must follow those.
   So are Bond's fidgets, but only those begin after a long idle time. */
static int hands_busy(u32 skeleton) {
    u32 state = rd32(skeleton + SKELETON_ANIMATION), a = state ? rd32(state + 76) : 0;
    return a && !rd32(rd32(PLAYER_DATA) + IDLE_TIME) && rd16(a + 4) >= 40 && rd8(a + 7);
}

/* The game's sleeves end in the air behind the elbow and point where Bond's shoulders would be. Shrinking the arm bones to
   the wrist leaves just the hand and its cuff. */
static void hide_arm(u32 bones, u32 shoulder, u32 wrist) {
    float at[3], none[3] = { 0 };
    rdv(bones + BONE_SIZE * wrist + 36, at);
    for (u32 b = shoulder; b < wrist; b++) for (u32 r = 0; r < 4; r++) wrv(bones + BONE_SIZE * b + 12 * r, r == 3 ? at : none);
}

/* Collapses a bone and all of its children to zero scale at an anchor bone. */
static void hide_subtree(u32 bones, u32 parents, u32 count, u32 root, u32 anchor_bone) {
    u8 drop[256] = { 0 };
    float at[3], none[3] = { 0 };
    if (root >= count) return;
    rdv(bones + BONE_SIZE * anchor_bone + 36, at);
    drop[root] = 1;
    for (u32 b = root + 1; b < count; b++) if (drop[rd8(parents + b) & 0x7f]) drop[b] = 1;
    for (u32 b = root; b < count; b++) if (drop[b]) for (u32 r = 0; r < 4; r++) wrv(bones + BONE_SIZE * b + 12 * r, r == 3 ? at : none);
}

/* Looks up a model attachment point by id and bone. */
static u32 find_point(u32 model, u32 id, u32 bone) {
    u32 p = rd32(model + MODEL_POINTS);
    for (int n = rd8(model + MODEL_POINT_COUNT); n > 0; n--, p += POINT_SIZE) if (rd32(p) == id && rd32(p + 4) == bone) return p;
    return 0;
}

/* The controller drives the left hand (and aligns the second pistol's barrel when dual-wielding). */
static void pin_left(u32 bones, u32 parents, u32 count, u32 point2, int dual) {
    u8 left[256] = { 0 };
    Bone wrist, hold, was, now;
    float v[3], held[3][3];
    for (u32 b = 1; b < count; b++) left[b] = b == LEFT_ARM || left[rd8(parents + b) & 0x7f];
    bone_read(bones + BONE_SIZE * LEFT_WRIST, &wrist);
    combine(palm[0], wrist.m, v);
    for (int i = 0; i < 3; i++) was.p[i] = wrist.p[i] + v[i];

    if (dual && count > GUN_OFF && point2) {
        float q[4], muzzle[3] = { 0 }, aim[3] = { 0, 0, 1 }, ahead[3] = { 0, 0, 1 }, hand[3];
        rdv(point2 + 8, muzzle); rdv(point2 + 20, q); q[3] = rdf(point2 + 32);
        aim[0] = 2 * (q[0] * q[2] + q[1] * q[3]); aim[1] = 2 * (q[1] * q[2] - q[0] * q[3]); aim[2] = 1 - 2 * (q[0] * q[0] + q[1] * q[1]);
        if (aim[2] < 0) for (int i = 0; i < 3; i++) aim[i] = -aim[i];
        bone_read(bones + BONE_SIZE * GUN_OFF, &hold);
        for (int r = 0; r < 3; r++) for (int i = 0; i < 3; i++) was.m[r][i] = hold.m[r][i] / LIFE_SIZE;
        for (int i = 0; i < 3; i++) v[i] = was.p[i] - hold.p[i];
        for (int k = 0; k < 3; k++) hand[k] = dot(v, was.m[k]) / LIFE_SIZE;
        frame(&g_vrs.off_held, held, now.p);
        for (int r = 0; r < 3; r++) {
            float axis[3] = { r == 0, r == 1, r == 2 };
            swing(aim, ahead, axis);
            combine(axis, held, now.m[r]);
        }
        for (int i = 0; i < 3; i++) v[i] = (muzzle[i] - hand[i]) * LIFE_SIZE;
        swing(aim, ahead, v);
        line[1][0] = -v[0]; line[1][1] = v[1];
        carry(bones, left, count, &was, &now, 1);
        return;
    }

    /* Pin the left forearm (bone 2) directly when using the watch laser so the game's bent-wrist animation never tilts the watch away from your arm. */
    if (hands_watch_laser()) {
        Bone b2;
        bone_read(bones + BONE_SIZE * 2, &b2);
        for (int r = 0; r < 3; r++) for (int i = 0; i < 3; i++) was.m[r][i] = b2.m[r][i] / LIFE_SIZE;
    } else {
        for (int r = 0; r < 3; r++) for (int i = 0; i < 3; i++) was.m[r][i] = wrist.m[r][i] / LIFE_SIZE;
    }
    frame(&g_vrs.off, now.m, now.p);
    carry(bones, left, count, &was, &now, 1);
    if (count > GUN_OFF && point2) hide_subtree(bones, parents, count, GUN_OFF, LEFT_WRIST);
}

static void pin(u32 skeleton) {
    u32 model = rd32(skeleton + SKELETON_MODEL), bones = rd32(skeleton + SKELETON_BONES), parents = rd32(model + MODEL_PARENTS);
    u32 point = find_point(model, MUZZLE, GUN), point2 = find_point(model, MUZZLE_OFF, GUN_OFF);
    u32 count = rd8(rd32(RIG_TABLE + 4 * rd8(model + MODEL_RIG)) + 2);
    int t = hands_weapon(), dual = hands_dual(), wlaser = hands_watch_laser();
    int gun = !wlaser && count > GUN && point, empty = wlaser || (count == GUN && !rd8(model + MODEL_POINT_COUNT));
    float q[4], muzzle[3] = { 0 }, aim[3] = { 0, 0, 1 }, ahead[3] = { 0, 0, 1 }, held[3][3], v[3], hand[3];
    Bone hold, wrist, was, now;
    u8 all[256];
    memset(all, 1, sizeof all);
    long_gun = 0;
    barrel_len = 0.30f;
    memset(line, 0, sizeof line);
    if (count < GUN) return;

    frame(&g_vrs.held, held, now.p);
    if (!gun && !empty) {
        memcpy(now.m, held, sizeof held);
        carry(bones, all, count, &now, &now, LIFE_SIZE);
    } else {
        if (gun) {
            rdv(point + 8, muzzle); rdv(point + 20, q); q[3] = rdf(point + 32);
            aim[0] = 2 * (q[0] * q[2] + q[1] * q[3]); aim[1] = 2 * (q[1] * q[2] - q[0] * q[3]); aim[2] = 1 - 2 * (q[0] * q[0] + q[1] * q[1]);
            if (aim[2] < 0) for (int i = 0; i < 3; i++) aim[i] = -aim[i];
        }
        bone_read(bones + BONE_SIZE * RIGHT_WRIST, &wrist);
        bone_read(bones + BONE_SIZE * (gun ? GUN : RIGHT_WRIST), &hold);
        combine(palm[1], wrist.m, v);
        for (int i = 0; i < 3; i++) was.p[i] = wrist.p[i] + v[i];
        memcpy(was.m, hold.m, sizeof was.m);
        for (int i = 0; i < 3; i++) v[i] = was.p[i] - hold.p[i];
        for (int k = 0; k < 3; k++) hand[k] = dot(v, hold.m[k]);
        for (int r = 0; r < 3; r++) {
            float axis[3] = { r == 0, r == 1, r == 2 };
            swing(aim, ahead, axis);
            combine(axis, held, now.m[r]);
        }
        for (int i = 0; i < 3 && gun; i++) v[i] = (muzzle[i] - hand[i]) * LIFE_SIZE;
        swing(aim, ahead, v);
        if (gun) { line[0][0] = -v[0]; line[0][1] = v[1]; barrel_len = v[2]; long_gun = !dual && v[2] > LONG_GUN; }
        carry(bones, all, count, &was, &now, LIFE_SIZE);
        if (wlaser || (!g_steady && !hands_busy(skeleton))) pin_left(bones, parents, count, point2, dual);
    }
    if (wlaser && count > GUN) hide_subtree(bones, parents, count, GUN, RIGHT_WRIST);
    if (hands_manual_reload() && mag_out[ammo_slot(t)]) {
        int b0 = mag_bone(t, 0), b1 = dual ? mag_bone(t, 1) : 0;
        if (b0 > 0 && (u32)b0 < count && (rd8(parents + (u32)b0) & 0x7f) == GUN) hide_subtree(bones, parents, count, (u32)b0, GUN);
        if (b1 > 0 && (u32)b1 < count && (rd8(parents + (u32)b1) & 0x7f) == GUN_OFF) hide_subtree(bones, parents, count, (u32)b1, GUN_OFF);
    }
    hide_arm(bones, RIGHT_ARM, RIGHT_WRIST);
    hide_arm(bones, LEFT_ARM, LEFT_WRIST - 1);

    /* Track the real 3D game Omega watch face directly from bone 2 (LEFT_FOREARM) using watch_78's exact dial point [0.051, 0.005, 0.608]. */
    Bone b2;
    bone_read(bones + BONE_SIZE * 2, &b2);
    float b2s = sqrtf(dot(b2.m[0], b2.m[0]));
    if (b2s > 0.05f) {
        float wp_w[3], wx_w[3], wy_w[3], wz_w[3], rel[3];
        /* Sit flush (1.9 mm above glass) inside the real 3D Omega Seamaster silver scalloped bezel on bone 2 so there is no Z-fighting and no parallax float. */
        float lx = 0.055f, ly = 0.005f, lz = 0.608f;
        for (int i = 0; i < 3; i++) {
            wp_w[i] = b2.p[i] + lx * b2.m[0][i] + ly * b2.m[1][i] + lz * b2.m[2][i];
            wz_w[i] = 0.996f * b2.m[0][i] + 0.088f * b2.m[1][i];
            wx_w[i] = b2.m[2][i];
        }
        norm3(wz_w); norm3(wx_w);
        cross(wz_w, wx_w, wy_w); norm3(wy_w);
        cross(wy_w, wz_w, wx_w);
        for (int i = 0; i < 3; i++) rel[i] = wp_w[i] - g_base_p[i];
        for (int k = 0; k < 3; k++) {
            live_watch.p[k]    = dot(rel,  g_base_m[k]);
            live_watch.m[0][k] = dot(wx_w, g_base_m[k]);
            live_watch.m[1][k] = dot(wy_w, g_base_m[k]);
            live_watch.m[2][k] = dot(wz_w, g_base_m[k]);
        }
        live_watch_ok = 1;
    }
}

/* (entity, skeleton, for skinning): works out where each bone is, once per step, then once more for drawing. */
void hle_PoseSkeleton(Cpu *c) {
    u32 data = rd32(PLAYER_DATA), skeleton = c->r[4];
    if (vr_playing() && data && c->r[3] == rd32(data + WEAPON_ENTITY) && !(rd32(skeleton + SKELETON_FLAGS) & BONES_READY)) {
        Cpu first = *c;
        first.r[5] = 0;
        o_8000d0b8(&first);
        vr_player_base(c, rd32(PLAYER_ENTITIES));
        pin(skeleton);
    }
    o_8000d0b8(c);
}

/* Follows each barrel to the first thing a shot would hit. */
static void cast_target(const Cpu *now, u32 who, int side) {
    Cpu c = *now;
    float from[3], along[3], to[3];
    hands_barrel(side, from, along);
    for (int i = 0; i < 3; i++) to[i] = from[i] + along[i] * RAY_LENGTH;
    c.r[1] -= 256;
    u32 sp = c.r[1], a = sp + 32, b = sp + 48, list = sp + 64;
    wrv(a, from); wrv(b, to);
    wr32(sp + 8, 0); wr32(list, 0);
    c.r[3] = a; c.r[4] = b; c.r[5] = rd32(who + 32); c.r[6] = who; c.r[7] = 0; c.r[8] = list; c.r[9] = 0; c.r[10] = SOLID;
    f_80108fc8(&c);
    u32 hit = rd32(list);
    if (hit) rdv(hit + 56, target[side]); else memcpy(target[side], to, sizeof target[side]);
    c.r[3] = list;
    f_801052f4(&c);
    target_seen[side] = 1;
}

void hands_target(const Cpu *now, u32 who) {
    target_seen[0] = target_seen[1] = 0;
    if (hands_weapon() == FISTS) return;
    vr_player_base(now, who);
    cast_target(now, who, 0);
    if (hands_dual()) cast_target(now, who, 1);
}

static void draw_disc(Blob *ui, const float *at, float r_in, float r_out, u32 c_in, u32 c_out) {
    for (int ring = 0; ring < 2; ring++) for (int k = 0; k < 12; k++) for (int j = 0; j < 3; j++) {
        float size = ring ? r_in : r_out, a = (float)(k + (j == 2)) * (float)M_PI / 6;
        float x = j ? size * cosf(a) : 0, y = j ? size * sinf(a) : 0;
        u32 col = ring ? c_in : c_out;
        UiVertex *o = (UiVertex *)blob_add(ui, sizeof *o);
        for (int i = 0; i < 3; i++) o->p[i] = at[i] + x * g_vrs.head.m[0][i] + y * g_vrs.head.m[1][i];
        o->uv[0] = -1; o->uv[1] = 0;
        for (int i = 0; i < 4; i++) o->c[i] = (u8)(col >> (24 - 8 * i));
    }
}

static void draw_shaded_box(Blob *ui, const Pose *p, const float *off, float hx, float hy, float hz, const u32 fc[6]) {
    static const s8 f[6][4][3] = {
        { {-1, 1,-1}, { 1, 1,-1}, { 1, 1, 1}, {-1, 1, 1} },
        { {-1,-1, 1}, { 1,-1, 1}, { 1,-1,-1}, {-1,-1,-1} },
        { {-1,-1, 1}, {-1, 1, 1}, { 1, 1, 1}, { 1,-1, 1} },
        { { 1,-1,-1}, { 1, 1,-1}, {-1, 1,-1}, {-1,-1,-1} },
        { {-1,-1,-1}, {-1, 1,-1}, {-1, 1, 1}, {-1,-1, 1} },
        { { 1,-1, 1}, { 1, 1, 1}, { 1, 1,-1}, { 1,-1,-1} },
    };
    static const int tri[6] = { 0, 1, 2, 0, 2, 3 };
    for (int s = 0; s < 6; s++) for (int t = 0; t < 6; t++) {
        const s8 *q = f[s][tri[t]];
        UiVertex *o = (UiVertex *)blob_add(ui, sizeof *o);
        for (int i = 0; i < 3; i++)
            o->p[i] = p->p[i] + (off[0] + (float)q[0] * hx) * p->m[0][i]
                              + (off[1] + (float)q[1] * hy) * p->m[1][i]
                              + (off[2] + (float)q[2] * hz) * p->m[2][i];
        o->uv[0] = -1; o->uv[1] = 0;
        for (int i = 0; i < 4; i++) o->c[i] = (u8)(fc[s] >> (24 - 8 * i));
    }
}

/* Detailed magazine: matte gunmetal body, flared polymer baseplate, and brass top round. */
static void draw_mag_box(Blob *ui, const Pose *p, float hx, float hy, float hz) {
    static const u32 body_c[6]  = { 0x1c2026ff, 0x181c22ff, 0x38404aff, 0x2c323cff, 0x242a32ff, 0x3e4652ff };
    static const u32 plate_c[6] = { 0x181a1eff, 0x101216ff, 0x20242aff, 0x1a1e24ff, 0x161a20ff, 0x262a32ff };
    static const u32 brass_c[6] = { 0xe8bc58ff, 0xa88030ff, 0xd4a444ff, 0xc09238ff, 0xb88c34ff, 0xdcb04cff };
    float body_off[3]  = { 0, 0, 0 };
    float plate_off[3] = { 0, -hy - 0.005f, 0.002f };
    float round_off[3] = { 0,  hy + 0.004f, -0.002f };
    draw_shaded_box(ui, p, body_off,  hx,         hy,      hz,         body_c);
    draw_shaded_box(ui, p, plate_off, hx * 1.22f, 0.006f,  hz * 1.18f, plate_c);
    draw_shaded_box(ui, p, round_off, hx * 0.55f, 0.0045f, hz * 0.85f, brass_c);
}

static void draw_beam(Blob *ui, const float *a, const float *b, float r, u32 col) {
    float dir[3], up[3] = { 0, 1, 0 }, s0[3], s1[3];
    for (int i = 0; i < 3; i++) dir[i] = b[i] - a[i];
    if (dot(dir, dir) < 1e-6f) return;
    norm3(dir);
    if (fabsf(dot(dir, up)) > 0.9f) { up[0] = 1; up[1] = 0; }
    cross(dir, up, s0); norm3(s0);
    cross(dir, s0, s1);
    for (int p = 0; p < 2; p++) {
        const float *side = p ? s1 : s0;
        for (int k = 0; k < 6; k++) {
            int far_end = k == 1 || k == 2 || k == 4, sg = k == 2 || k == 4 || k == 5;
            UiVertex *o = (UiVertex *)blob_add(ui, sizeof *o);
            for (int i = 0; i < 3; i++) o->p[i] = (far_end ? b[i] : a[i]) + (sg ? r : -r) * side[i];
            o->uv[0] = -1; o->uv[1] = 0;
            for (int i = 0; i < 4; i++) o->c[i] = (u8)(col >> (24 - 8 * i));
        }
    }
}

static void draw_ring_arc(Blob *ui, const Pose *p, float r0, float r1, float a0, float a1, int segs, float z, u32 col) {
    if (segs < 1 || fabsf(a1 - a0) < 1e-4f) return;
    static const int tri[6] = { 0, 1, 2, 0, 2, 3 };
    for (int k = 0; k < segs; k++) {
        float t0 = a0 + (a1 - a0) * (float)k / (float)segs;
        float t1 = a0 + (a1 - a0) * (float)(k + 1) / (float)segs;
        float c0 = cosf(t0), s0 = sinf(t0), c1 = cosf(t1), s1 = sinf(t1);
        float px[4] = { r0 * c0, r1 * c0, r1 * c1, r0 * c1 };
        float py[4] = { r0 * s0, r1 * s0, r1 * s1, r0 * s1 };
        for (int j = 0; j < 6; j++) {
            UiVertex *o = (UiVertex *)blob_add(ui, sizeof *o);
            for (int i = 0; i < 3; i++)
                o->p[i] = p->p[i] + px[tri[j]] * p->m[0][i] + py[tri[j]] * p->m[1][i] + z * p->m[2][i];
            o->uv[0] = -1; o->uv[1] = 0;
            for (int i = 0; i < 4; i++) o->c[i] = (u8)(col >> (24 - 8 * i));
        }
    }
}

/* Replaces the dial face of Bond's actual 3D game Omega Seamaster watch (bone 2) with a dark watchface
   featuring outer-edge circular Health and Armor arcs and crisp centered ammo/gadget readout. */
static void draw_watch(Blob *ui, u32 data) {
    Pose wp;
    watch_pose(&wp);

    /* Back-face cull so the dial only shows on the actual crystal side and never backwards through the palm. */
    float to_eye[3];
    for (int i = 0; i < 3; i++) to_eye[i] = g_vrs.head.p[i] - wp.p[i];
    if (dot(to_eye, wp.m[2]) <= 0.02f) return;

    int t = hands_weapon(), wlaser = hands_watch_laser(), has_laser = owned_laser(data) != 0;
    float r_rim = 0.0114f, r_dial = 0.0106f;
    int near_watch = hands_at_watch();

    /* Thin inner chapter ring + dark deep-navy Omega watchface dial sitting inside the real 3D silver bezel. */
    draw_ring_arc(ui, &wp, r_dial, r_rim, 0, 2 * (float)M_PI, 24, 0.0002f, wlaser ? 0x48d8f8e8 : (has_laser && near_watch) ? 0xe8b848e0 : 0x1e2a38d8);
    draw_ring_arc(ui, &wp, 0.0f, r_dial + 0.0002f, 0, 2 * (float)M_PI, 24, 0.0001f, 0x06101af4);

    /* Subtle 12-hour dial tick marks around the inner edge. */
    for (int h = 0; h < 12; h++) {
        float a = (float)h * (float)M_PI / 6.0f;
        draw_ring_arc(ui, &wp, r_dial - 0.0010f, r_dial - 0.0002f, a - 0.025f, a + 0.025f, 1, 0.0004f, (h % 3 == 0) ? 0xb8c8d8cc : 0x586c8090);
    }

    float hp = data ? rdf(data + HEALTH_OFF) : 0, ar = data ? rdf(data + ARMOR_OFF) : 0;
    if (hp < 0) hp = 0;
    if (hp > 100) hp = 100;
    if (ar < 0) ar = 0;
    if (ar > 100) ar = 100;
    u32 hp_col = hp >= 60 ? 0x38d068ff : hp >= 30 ? 0xe0a430ff : 0xe83828ff;

    /* Health arc along the left outer rim of the dial, Armor arc along the right outer rim. */
    float r_arc0 = r_dial - 0.0022f, r_arc1 = r_dial - 0.0006f;
    float gap = 0.14f, span = (float)M_PI - 2 * gap;
    draw_ring_arc(ui, &wp, r_arc0, r_arc1, (float)M_PI * 0.5f + gap, (float)M_PI * 1.5f - gap, 16, 0.0005f, 0x162634e0);
    draw_ring_arc(ui, &wp, r_arc0, r_arc1, -(float)M_PI * 0.5f + gap, (float)M_PI * 0.5f - gap, 16, 0.0005f, 0x162634e0);
    if (hp > 0.5f) {
        float a_start = (float)M_PI * 1.5f - gap;
        float a_end = a_start - span * (hp / 100.0f);
        draw_ring_arc(ui, &wp, r_arc0, r_arc1, a_end, a_start, 16, 0.0007f, hp_col);
    }
    if (ar > 0.5f) {
        float a_start = -(float)M_PI * 0.5f + gap;
        float a_end = a_start + span * (ar / 100.0f);
        draw_ring_arc(ui, &wp, r_arc0, r_arc1, a_start, a_end, 16, 0.0007f, 0x48a8f0ff);
    }

    /* Crisp centered readout inside the dark watch dial. */
    Pose fg = wp;
    for (int i = 0; i < 3; i++) fg.p[i] += 0.0007f * wp.m[2][i];
    char buf[24];
    int slot = ammo_slot(t), ammo_idx = (t > 0 && t < 114) ? rd8(weapon_def(t) + 144) : 0;
    int clip = data && t > 0 && t < 114 ? (s16)rd16(data + 336 + 12 * (u32)slot) : 0;
    int res = data && ammo_idx > 0 ? (s16)rd16(data + 264 + 2 * (u32)ammo_idx) : 0;

    if (wlaser) {
        snprintf(buf, sizeof buf, "Q%d", clip);
        float tw = ui_text_width(buf, 0.0038f);
        ui_text(ui, &fg, -tw * 0.5f, 0.0020f, 0.0038f, buf, 0x58f4ffff);
    } else if (ammo_idx > 0 && t < 74) {
        snprintf(buf, sizeof buf, "%d", clip);
        u32 acol = clip == 0 ? 0xff5040ff : clip <= 3 ? 0xffb840ff : 0xf2f6faff;
        float tw = ui_text_width(buf, 0.0048f);
        ui_text(ui, &fg, -tw * 0.5f, 0.0022f, 0.0048f, buf, acol);
        snprintf(buf, sizeof buf, "/%d", res);
        float rw = ui_text_width(buf, 0.0028f);
        ui_text(ui, &fg, -rw * 0.5f, -0.0014f, 0.0028f, buf, 0x98b0c8ff);
    } else {
        const char *lbl = t == 80 || t == 81 ? "GRAP" : t == 84 || t == 85 ? "CAM" : t == 86 || t == 87 ? "DEC" : t == 88 ? "CLAW" : t == 74 || t == 76 ? "STUN" : "007";
        float tw = ui_text_width(lbl, 0.0038f);
        ui_text(ui, &fg, -tw * 0.5f, 0.0012f, 0.0038f, lbl, 0xd8e4f0ff);
    }

    /* Compact bottom status cue on the lower watch face. */
    u32 tgt = data ? rd32(data + 2052) : 0;
    int tgt_kind = tgt ? rd8(tgt + 207) : 0;
    u32 cam = rd32(0x802be850u);
    int specs = cam ? rd16(cam + 482) : 0;
    int grap_zone = data && rd8(data + 2275) == 2;
    int grappling = data && rd8(data + 260) != 0;
    const char *cue = 0;
    u32 ccol = 0x80a0b8ff;
    if (wlaser) { cue = "LASER"; ccol = 0x48f8ffff; }
    else if (grappling) { cue = "ZIP"; ccol = 0x40ff98ff; }
    else if ((t == 80 || t == 81) && grap_zone) { cue = "HOOK"; ccol = 0x40ff98ff; }
    else if ((t == 86 || t == 87) && tgt && tgt_kind == 58) { cue = "LOCK"; ccol = 0x58ff68ff; }
    else if (t == 88 && tgt && tgt_kind == 73) { cue = "LOCK"; ccol = 0x58ff68ff; }
    else if (specs == 1) { cue = "NIGHT"; ccol = 0x58ff88ff; }
    else if (specs == 2) { cue = "X-RAY"; ccol = 0x90d8ffff; }
    if (cue) {
        float cw = ui_text_width(cue, 0.0026f);
        ui_text(ui, &fg, -cw * 0.5f, -0.0044f, 0.0026f, cue, ccol);
    }
}

static void draw_gadget_picker(Blob *ui) {
    if (!gadget_open || !gadget_count) return;
    float first = GPICK_TOP - 0.062f, bot = first - (float)gadget_count * GPICK_RH - 0.010f;
    ui_box(ui, &gadget_board, -GPICK_HW - 0.005f, GPICK_TOP + 0.005f, GPICK_HW + 0.005f, bot - 0.005f, 0x38b8e0ff);
    ui_box(ui, &gadget_board, -GPICK_HW, GPICK_TOP, GPICK_HW, bot, 0x101822f4);
    Pose fg = gadget_board;
    for (int i = 0; i < 3; i++) fg.p[i] += 0.0005f * gadget_board.m[2][i];
    ui_text(ui, &fg, -GPICK_HW + 0.014f, GPICK_TOP - 0.024f, 0.020f, "Q-GADGETS", 0x58e0ffff);
    int cur = hands_weapon();
    for (int i = 0; i < gadget_count; i++) {
        float y = first - (float)i * GPICK_RH;
        if (i == gadget_line) ui_box(ui, &fg, -GPICK_HW + 0.008f, y + GPICK_RH * 0.44f, GPICK_HW - 0.008f, y - GPICK_RH * 0.44f, 0x1c5878ff);
        int id = gadget_ids[i];
        u32 col = id == cur ? 0x60f8ffff : i == gadget_line ? 0xffffffff : 0xd0dce8ff;
        ui_text(ui, &fg, -GPICK_HW + 0.016f, y, 0.019f, gadget_name(id), col);
    }
    /* Weapon-hand selection laser onto the gadget picker. */
    float end[3];
    for (int i = 0; i < 3; i++)
        end[i] = gadget_hit ? gadget_board.p[i] + gadget_hit_at[0] * gadget_board.m[0][i] + gadget_hit_at[1] * gadget_board.m[1][i] : g_vrs.hand.p[i] - 0.8f * g_vrs.hand.m[2][i];
    draw_beam(ui, g_vrs.hand.p, end, 0.0012f, 0x50e8ffd0);
    if (gadget_hit) ui_box(ui, &fg, gadget_hit_at[0] - 0.004f, gadget_hit_at[1] + 0.004f, gadget_hit_at[0] + 0.004f, gadget_hit_at[1] - 0.004f, 0x80f8ffff);
}

/* Aiming dot(s), wrist laser beam, Bond HUD watch, gadget picker, scope readout, and manual reload cues. */
void hands_draw(Blob *ui) {
    /* Subtle VR laser pointer onto the floating passthrough screen during menus, cutscenes, or driving. */
    if (!vr_playing()) {
        if (!g_settings_open && !g_driving) {
            float dir[3] = { -g_vrs.hand.m[2][0], -g_vrs.hand.m[2][1], -g_vrs.hand.m[2][2] };
            float dz = dir[2];
            if (dz < -0.15f) {
                float t = (-2.4f - g_vrs.hand.p[2]) / dz;
                if (t > 0.1f && t < 5.0f) {
                    float hx = g_vrs.hand.p[0] + t * dir[0], hy = g_vrs.hand.p[1] + t * dir[1];
                    if (fabsf(hx) <= 1.45f && fabsf(hy) <= 1.10f) {
                        float hit[3] = { hx, hy, -2.39f };
                        draw_beam(ui, g_vrs.hand.p, hit, 0.0014f, 0x58e4ff88);
                        draw_disc(ui, hit, 0.008f, 0.012f, 0x80f8ffff, 0x00000060);
                    }
                }
            }
        }
        return;
    }
    u32 data = rd32(PLAYER_DATA);
    int mode = settings_value(S_DOT), dual = hands_dual(), wlaser = hands_watch_laser(), scoping = hands_scoping();

    /* Tiny aiming dot(s) — off by default in VR settings so iron sights shine; Nightfire's own laser beam renders naturally. */
    for (int s = 0; s < (dual ? 2 : 1); s++) {
        if (!target_seen[s]) continue;
        float at[3], v[3];
        for (int i = 0; i < 3; i++) v[i] = target[s][i] - g_base_p[i];
        for (int k = 0; k < 3; k++) at[k] = dot(v, g_base_m[k]);
        for (int i = 0; i < 3; i++) v[i] = at[i] - g_vrs.head.p[i];
        float away = sqrtf(dot(v, v));

        if (mode == DOT_OFF || (scoping && s == 0) || gadget_open) continue;
        if (mode == DOT_AIMING && !wlaser && !g_steady && (s ? g_vrs.off_grip < 0.5f && g_vrs.off_trig < 0.1f : g_vrs.grip < 0.5f)) continue;
        int tw = hands_weapon();
        u32 tgt = data ? rd32(data + 2052) : 0;
        int tk = tgt ? rd8(tgt + 207) : 0;
        int locked = ((tw == 80 || tw == 81) && data && rd8(data + 2275) == 2) ||
                     ((tw == 86 || tw == 87) && tgt && tk == 58) ||
                     (tw == 88 && tgt && tk == 73);
        u32 dot_col = wlaser ? 0x40f4ffff : (s == 0 && locked) ? 0x48ff78ff : 0xff3c28ff;
        float r_in = fmaxf(0.0018f, away * 0.0018f), r_out = fmaxf(0.0027f, away * 0.0027f);
        draw_disc(ui, at, r_in, r_out, dot_col, 0x00000090);
    }

    /* Bond 3D Omega Q-Watch HUD on the off-hand wrist and floating gadget picker */
    draw_watch(ui, data);
    draw_gadget_picker(ui);

    if (!hands_manual_reload()) return;
    if (holding_mag) draw_mag_box(ui, &g_vrs.off, 0.014f, 0.055f, 0.020f);
    if (drop_t > 0) {
        for (int s = 0; s < drop_count; s++) {
            Pose p = drop_pose[s];
            p.p[1] -= 0.05f + 0.5f * 9.8f * drop_t * drop_t;
            draw_mag_box(ui, &p, 0.013f, 0.050f, 0.018f);
        }
    }
    int t = hands_weapon(), slot = ammo_slot(t);
    int clip = data ? (s16)rd16(data + 336 + 12 * (u32)slot) : 0;
    int has_res = hands_has_reserve(data);
    u32 col = 0;
    if (snap_flash > 0) col = 0x40e870ff;
    else if (mag_out[slot] && has_res) col = holding_mag ? 0x40d8ffff : 0xffb838ff;
    else if (clip == 0 && has_res) col = 0xff4830ff;
    if (col) {
        float mw[3];
        magwell_pos(&g_vrs.held, mw);
        draw_disc(ui, mw, 0.014f, 0.020f, col, 0x00000096);
        if (dual) {
            magwell_pos(&g_vrs.off_held, mw);
            draw_disc(ui, mw, 0.014f, 0.020f, col, 0x00000096);
        }
    }
}

/* (player data, crosshair element): the game's crosshair and scope pictures sit in the middle of the view, not where the gun points.
   Q-Camera (84/85) keeps its native HUD viewfinder (slot 11) while still hiding the stray center crosshair sprite. */
void hle_Crosshair(Cpu *c) {
    int w = hands_weapon();
    if (g_vr && (w == 84 || w == 85)) {
        u32 el = c->r[4];
        o_800ece88(c);
        if (el) wr8(el + 56, 0xff);
        return;
    }
    if (g_vr && c->r[4]) { wr8(c->r[4] + 56, 0xff); c->r[4] = 0; }
    o_800ece88(c);
}
