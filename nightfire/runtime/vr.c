/* Head and hand tracking applied to the shooter. NF_VR=1 turns it on. */
#include "vr.h"
#include "funcs.h"

#define CAMERAS 0x802be850u
#define CAMERA_FOV 260
#define CAMERA_LEFT 264
#define CAMERA_UP 276
#define CAMERA_FORWARD 288
#define CAMERA_POSITION 300
#define CAMERA_INVERSE 312
#define CAMERA_RIGHT 360
#define CAMERA_END 408
#define ENTITY_DATA 176
#define ENTITY_YAW 64
#define ENTITY_YAW_BEFORE 76
#define PLAYER_PITCH 2092 /* fraction of a right angle */
#define ENTITY_MATRIX 112
#define ENTITY_MATRIX_POSITION 148
#define AIM_RANGE 256.0f

/* The game draws weapons at a fixed place in front of the eyes, barrel straight ahead. Measured on the pistol. */
static const float grip[3] = { 0.265f, -0.25f, -0.60f };

int g_vr;
VrState g_vrs;
static u32 fields, camera_field, steer_field;
static float heading, steered;     /* world yaw of tracking space's forward, and the yaw last given to the player */
float g_base_p[3], g_base_m[3][3];

void pose_from_text(Pose *p, const char *s) {
    float a[6] = { 0 };
    if (s) sscanf(s, "%f:%f:%f:%f:%f:%f", a, a + 1, a + 2, a + 3, a + 4, a + 5);
    float r = (float)M_PI / 180, cy = cosf(a[0] * r), sy = sinf(a[0] * r), cp = cosf(a[1] * r), sp = sinf(a[1] * r), cr = cosf(a[2] * r), sr = sinf(a[2] * r);
    float x[3] = { cy, 0, -sy }, y[3] = { sy * sp, cp, cy * sp }, z[3] = { sy * cp, -sp, cy * cp };
    for (int i = 0; i < 3; i++) {
        p->m[0][i] = x[i] * cr + y[i] * sr;
        p->m[1][i] = y[i] * cr - x[i] * sr;
        p->m[2][i] = z[i];
        p->p[i] = a[3 + i];
    }
}

void vr_init(void) {
    g_vr = getenv("NF_VR") != 0;
    if (!g_vr) return;
    settings_load();
    g_vrs.eye_x[0] = -0.0315f; g_vrs.eye_x[1] = 0.0315f;
    g_vrs.fov[0] = (Fov){ 1.19f, 0.84f, 0.97f, 1.19f };
    g_vrs.fov[1] = (Fov){ 0.84f, 1.19f, 0.97f, 1.19f };
}

void vr_field(void) { fields++; }

static int in_cutscene;

int vr_cutscene(void) {
    if (g_driving) return 0;
    u32 data = rd32(PLAYER_DATA);
    return in_cutscene || (data && rd8(data + 2260) != 0);
}

static int detect_cutscene(u32 cam) {
    u32 data = rd32(PLAYER_DATA), who = rd32(0x802be87cu);
    if (data && rd8(data + 2260) != 0) return 1;
    if (cam && rd32(cam + 36) != 0) return 1;
    if (cam && who) {
        float cp[3], wp[3];
        rdv(cam + CAMERA_POSITION, cp);
        rdv(who + 36, wp);
        if (hypotf(cp[0] - wp[0], cp[2] - wp[2]) > 0.85f) return 1;
    }
    return 0;
}

static int vr_cinema(void) { return settings_value(S_VIEW) == VIEW_SCREEN; }

int vr_stereo(void) { return g_vr && !vr_cinema() && camera_field && fields - camera_field < 3 && !vr_cutscene(); }

int vr_playing(void) { return !vr_cinema() && steer_field && fields - steer_field < 4 && !vr_cutscene(); }

static float wrap(float a) { return remainderf(a, 2 * (float)M_PI); }

void vr_to_world(const float *v, float *o) {
    for (int i = 0; i < 3; i++) o[i] = v[0] * g_base_m[0][i] + v[1] * g_base_m[1][i] + v[2] * g_base_m[2][i];
}

/* The standing point and heading the game gives the player. Its pitch, roll and shake are dropped: only the head moves the view.
   While the player is in control the heading is ours; a scripted camera brings its own. */
static void read_base(void) {
    u32 cam = rd32(CAMERAS);
    float f[3];
    rdv(cam + CAMERA_POSITION, g_base_p); rdv(cam + CAMERA_FORWARD, f);
    float n = sqrtf(f[0] * f[0] + f[2] * f[2]);
    if (n < 0.001f) return;
    float yaw = atan2f(f[0], f[2]);
    if (steer_field && fabsf(wrap(yaw - steered)) < (vr_playing() ? 0.35f : 0.01f)) yaw = heading;
    f[0] = sinf(yaw); f[2] = cosf(yaw);
    float m[3][3] = { { -f[2], 0, f[0] }, { 0, 1, 0 }, { -f[0], 0, -f[2] } };
    memcpy(g_base_m, m, sizeof m);
}

/* The same while the game's logic runs. The camera is only up to date for drawing, so this asks for the player's eye. */
void vr_player_base(const Cpu *now, u32 who) {
    Cpu c = *now;
    c.r[1] -= 64;
    u32 out = c.r[1] + 32;
    c.r[3] = out; c.r[4] = who; c.r[5] = 0;
    o_800dcd60(&c);
    rdv(out, g_base_p);
    float m[3][3] = { { -cosf(heading), 0, sinf(heading) }, { 0, 1, 0 }, { -sinf(heading), 0, -cosf(heading) } };
    memcpy(g_base_m, m, sizeof m);
}

/* The player faces where the head looks, so walking, doors and enemies all agree with the view. Turns made by the stick or
   by the game itself move the heading of the whole tracking space. */
void hle_PlayerThink(Cpu *c) {
    u32 who = c->r[3], data = rd32(who + ENTITY_DATA);
    int ours = g_vr && !vr_cinema() && data == rd32(PLAYER_DATA) && !vr_cutscene();
    if (ours) {
        /* Force Nightfire's dual-analog control scheme (0 = Move/Strafe on left stick) so Quest profiles never turn on left stick X. */
        u32 pctrl = 0x8029ec14u + 344u * (u32)rd8(data + 2258);
        if (rd16(pctrl + 14) != 0) wr16(pctrl + 14, 0);
        play_track();
        hands_track();
        hands_step(c, who);
        float yaw = rdf(who + ENTITY_YAW), head = atan2f(g_vrs.head.m[0][2], g_vrs.head.m[0][0]);
        if (vr_playing() || (steer_field && fabsf(wrap(yaw - steered)) < 0.01f)) heading += wrap(yaw - steered); else heading = yaw;
        heading = wrap(heading - g_turn);
        g_turn = 0;
        steered = wrap(heading - head);
        wrf(who + ENTITY_YAW, steered); wrf(who + ENTITY_YAW_BEFORE, steered);
        wrf(data + PLAYER_PITCH, asinf(fmaxf(-1, fminf(1, -g_vrs.head.m[2][1]))) / (float)M_PI_2);
        steer_field = fields;
    }
    Cpu before = *c;
    o_800e14b0(c);
    if (ours) hands_target(&before, who);
}

static void apply_head_camera(u32 cam) {
    float v[3], p[3];
    vr_to_world(g_vrs.head.m[0], v);
    wrv(cam + CAMERA_RIGHT, v);
    for (int i = 0; i < 3; i++) v[i] = -v[i];
    wrv(cam + CAMERA_LEFT, v);
    vr_to_world(g_vrs.head.m[1], v);
    wrv(cam + CAMERA_UP, v); wrv(cam + CAMERA_RIGHT + 12, v);
    vr_to_world(g_vrs.head.m[2], v);
    for (int i = 0; i < 3; i++) v[i] = -v[i];
    wrv(cam + CAMERA_FORWARD, v); wrv(cam + CAMERA_RIGHT + 24, v);
    vr_to_world(g_vrs.head.p, p);
    for (int i = 0; i < 3; i++) p[i] += g_base_p[i];
    wrv(cam + CAMERA_POSITION, p); wrv(cam + CAMERA_RIGHT + 36, p);
}

/* Everything drawn, and everything culled, uses the camera object. It holds the head pose for the length of the draw
   so that the game's own logic keeps seeing the camera it set. The field of view is widened to hold both eyes. */
void hle_DrawFrame(Cpu *c) {
    u32 cam = rd32(CAMERAS);
    if (!g_vr || !cam || vr_cinema()) { in_cutscene = 0; o_800721a0(c); return; }
    in_cutscene = detect_cutscene(cam);
    if (in_cutscene) { o_800721a0(c); return; }
    u8 saved[CAMERA_END - CAMERA_FOV];
    memcpy(saved, g_mem + cam + CAMERA_FOV, sizeof saved);
    play_track();
    read_base();
    apply_head_camera(cam);
    wrf(cam + CAMERA_FOV, 2 * atanf(1.25f));
    Cpu before = *c;
    c->r[3] = cam + CAMERA_LEFT; c->r[4] = cam + CAMERA_INVERSE;
    f_8006893c(c);
    *c = before;
    camera_field = fields;
    o_800721a0(c);
    memcpy(g_mem + cam + CAMERA_FOV, saved, sizeof saved);
}

/* Feeds the tracked VR head pose into the game's 3D audio listener so sounds pan with your head. */
void hle_AudioListener(Cpu *c) {
    u32 cam = rd32(CAMERAS);
    if (!vr_playing() || !cam) { o_80065648(c); return; }
    u8 saved[CAMERA_END - CAMERA_FOV];
    memcpy(saved, g_mem + cam + CAMERA_FOV, sizeof saved);
    read_base();
    apply_head_camera(cam);
    o_80065648(c);
    memcpy(g_mem + cam + CAMERA_FOV, saved, sizeof saved);
}

/* (entity, player data): positions the weapon relative to the eyes and the player's facing. Moves it from there into the hand. */
void hle_PlaceWeapon(Cpu *c) {
    u32 who = c->r[3], data = c->r[4];
    o_800f19d4(c);
    if (!vr_playing() || data != rd32(PLAYER_DATA)) return;
    u32 gun = rd32(data + WEAPON_ENTITY);
    float yaw = rdf(who + ENTITY_YAW), pitch = rdf(data + PLAYER_PITCH) * (float)M_PI_2, axes[4][3];
    float cy = cosf(yaw), sy = sinf(yaw), cp = cosf(pitch), sp = sinf(pitch);
    float view[3][3] = { { -cy, 0, sy }, { -sy * sp, cp, -cy * sp }, { -sy * cp, -sp, -cy * cp } };
    vr_player_base(c, who);
    for (u32 r = 0; r < 3; r++) rdv(gun + ENTITY_MATRIX + 12 * r, axes[r]);
    rdv(gun + ENTITY_MATRIX_POSITION, axes[3]);
    for (int i = 0; i < 3; i++) axes[3][i] -= g_base_p[i];
    for (u32 r = 0; r < 4; r++) {
        float held[3] = { 0 }, world[3];
        for (int k = 0; k < 3; k++) {
            float local = axes[r][0] * view[k][0] + axes[r][1] * view[k][1] + axes[r][2] * view[k][2] - (r == 3 ? grip[k] : 0);
            for (int i = 0; i < 3; i++) held[i] += local * g_vrs.held.m[k][i];
        }
        for (int i = 0; i < 3 && r == 3; i++) held[i] += g_vrs.held.p[i];
        vr_to_world(held, world);
        for (int i = 0; i < 3 && r == 3; i++) world[i] += g_base_p[i];
        wrv(r == 3 ? gun + ENTITY_MATRIX_POSITION : gun + ENTITY_MATRIX + 12 * r, world);
    }
}

#define DUAL_ALT 2268

static int in_shot;

static int shot_offhand(void) {
    u32 data = rd32(PLAYER_DATA);
    return data && hands_dual() && rd8(data + DUAL_ALT) == 0;
}

/* (out, entity): the point a shot is aimed at. */
void hle_AimPoint(Cpu *c) {
    u32 out = c->r[4], who = c->r[3];
    o_800f29ac(c);
    if (!vr_playing() || rd32(who + ENTITY_DATA) != rd32(PLAYER_DATA)) return;
    float d[3], p[3];
    vr_player_base(c, who);
    hands_barrel(shot_offhand(), p, d);
    for (int i = 0; i < 3; i++) p[i] += d[i] * AIM_RANGE;
    wrv(out, p);
}

/* (out, entity, camera axes out or 0): where a shot starts. Other callers want the player's eye and keep it. */
void hle_EyePoint(Cpu *c) {
    u32 out = c->r[3], who = c->r[4];
    o_800dcd60(c);
    if (!in_shot || !vr_playing() || rd32(who + ENTITY_DATA) != rd32(PLAYER_DATA)) return;
    float p[3], d[3];
    vr_player_base(c, who);
    hands_barrel(shot_offhand(), p, d);
    wrv(out, p);
}

void hle_Shoot(Cpu *c) {
    int ours = vr_playing() && c->r[3] && rd32(c->r[3] + ENTITY_DATA) == rd32(PLAYER_DATA);
    in_shot++;
    o_800f2b14(c);
    in_shot--;
    if (!ours) return;
    int w = hands_weapon(), off = shot_offhand(), phys = off ? !play_hand() : play_hand();
    if (hands_watch_laser()) { platform_haptic(!play_hand(), 0.28f, 40); return; }
    if (w == 84 || w == 85) { platform_haptic(play_hand(), 0.40f, 25); return; }
    if (w >= 74) { platform_haptic(play_hand(), 0.45f, 40); return; }
    if (w <= 1) { platform_haptic(play_hand(), 0.35f, 30); return; }
    int heavy = (w >= 28 && w <= 51) || (w >= 65 && w <= 69);
    int rifle = w >= 22 && w <= 27;
    float rec = heavy ? 1.0f : rifle ? 0.72f : 0.55f;
    float amp = heavy ? 0.95f : rifle ? 0.80f : 0.65f;
    int ms = heavy ? 75 : rifle ? 55 : 45;
    hands_recoil(off, g_steady ? rec * 0.55f : rec);
    platform_haptic(phys, amp, ms);
    if (g_steady && !off) platform_haptic(!phys, amp * 0.45f, ms - 15);
}

/* (player data, weapon entity, weapon def): picks the fire animation and flips the dual-pistol side. */
void hle_FireAnim(Cpu *c) {
    if (vr_playing() && c->r[3] == rd32(PLAYER_DATA)) hands_select_barrel(c->r[3]);
    o_800f1b2c(c);
}

/* (entity, check_only): blocks automatic and button reloads when manual reload is active. */
void hle_ReloadClip(Cpu *c) {
    if (vr_playing() && rd32(c->r[3] + ENTITY_DATA) == rd32(PLAYER_DATA) && c->r[4] && hands_manual_reload()) {
        c->r[3] = 0;
        return;
    }
    o_800ef930(c);
}

/* (entity): keeps an empty manual-reload gun in hand while reserve ammo remains. */
void hle_OutOfAmmo(Cpu *c) {
    u32 data = rd32(c->r[3] + ENTITY_DATA);
    if (vr_playing() && data == rd32(PLAYER_DATA) && hands_manual_reload() && hands_has_reserve(data)) return;
    o_800f0938(c);
}

/* (player data, hit pos): redirects the Q-Laser beam origin from the gun model to the off-hand watch bezel. */
void hle_LaserBeam(Cpu *c) {
    u32 data = c->r[3], hit = c->r[4];
    o_800f2580(c);
    if (!vr_playing() || data != rd32(PLAYER_DATA) || !hands_watch_laser()) return;
    u32 beam = rd32(data + 1904), who = rd32(0x802be87cu);
    if (!beam || !who) return;
    float from[3], along[3];
    vr_player_base(c, who);
    hands_barrel(0, from, along);
    Cpu b = *c;
    b.r[1] -= 64;
    u32 pos = b.r[1] + 16;
    wrv(pos, from);
    b.r[3] = beam; b.r[4] = pos; b.r[5] = hit;
    f_800f2484(&b);
}

/* (player data, flag): hides the duplicate 2D weapon/ammo (slot 0) and health/armor (slot 1) HUD when Watch-only mode is selected,
   keeping objectives, subtitles, Q-Specs, and gadget overlays untouched. */
void hle_HudUpdate(Cpu *c) {
    u32 data = c->r[3], hud = data ? rd32(data + 1892) : 0;
    if (vr_playing() && hud && data == rd32(PLAYER_DATA)) {
        u8 show = settings_value(S_HUD) == HUD_BOTH ? 1 : 0;
        wr8(hud + 32 * 0 + 36, show);
        wr8(hud + 32 * 1 + 36, show);
        int w = hands_weapon();
        if (w != 84 && w != 85) wr8(hud + 32 * 11 + 36, 0);
    }
    o_800e83e4(c);
}

/* (entity): scans along the weapon for keypads (Q-Decryptor), Q-Claw targets, and enemies; cast from the VR hand barrel. */
void hle_TargetScan(Cpu *c) {
    int ours = vr_playing() && c->r[3] && rd32(c->r[3] + ENTITY_DATA) == rd32(PLAYER_DATA);
    if (ours) in_shot++;
    o_800f5698(c);
    if (ours) in_shot--;
}
