/* Super Monkey Ball AR / VR runtime:
 * - Floating AR tabletop stage in passthrough (default)
 * - Physical 1-hand wrist grab-tilt AND 2-hand wooden-labyrinth tray tilt
 * - Seamless optional classic Left Thumbstick control
 * - Both-triggers stage repositioning, yaw rotation, and pinch scaling */
#include "vr.h"
#include "list.h"
#include <math.h>
#include <string.h>

int g_vr;
VrState g_vrs;
float g_vignette;
u32 g_haptic_events;
float g_turn;
float g_base_p[3], g_base_m[3][3] = { { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } };
int g_steady;
short g_grip[129][6];
DollhouseAnchor g_dollhouse;
PikminPointer g_pointer;

static int s_recentre_pending = 1;
static Centre s_centre;
static float s_prev_grip_dist;
static int s_pinch_scaling;
static float s_move_mid0[3];
static float s_move_p0[3];
static float s_move_yaw0;
static float s_move_ang0;

static float clampf_vr(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }

static void pose_id(Pose *p) {
    memset(p, 0, sizeof *p);
    p->m[0][0] = p->m[1][1] = p->m[2][2] = 1.0f;
}

static void mat_yaw(float yaw, float m[3][3]) {
    float c = cosf(yaw), s = sinf(yaw);
    m[0][0] = c;  m[0][1] = 0; m[0][2] = -s;
    m[1][0] = 0;  m[1][1] = 1; m[1][2] = 0;
    m[2][0] = s;  m[2][1] = 0; m[2][2] = c;
}

void pose_from_text(Pose *p, const char *s) {
    float y = 0, pi = 0, r = 0, x = 0, yy = 0, z = 0;
    pose_id(p);
    if (!s) return;
    sscanf(s, "%f:%f:%f:%f:%f:%f", &y, &pi, &r, &x, &yy, &z);
    p->p[0] = x; p->p[1] = yy; p->p[2] = z;
    float d = 3.14159265f / 180.0f;
    float cy = cosf(y * d), sy = sinf(y * d);
    float cp = cosf(pi * d), sp = sinf(pi * d);
    float cr = cosf(r * d), sr = sinf(r * d);
    p->m[0][0] = cy * cr + sy * sp * sr;
    p->m[0][1] = cp * sr;
    p->m[0][2] = -sy * cr + cy * sp * sr;
    p->m[1][0] = -cy * sr + sy * sp * cr;
    p->m[1][1] = cp * cr;
    p->m[1][2] = sy * sr + cy * sp * cr;
    p->m[2][0] = sy * cp;
    p->m[2][1] = -sp;
    p->m[2][2] = cy * cp;
}

void vr_init(void) {
    const char *env = getenv("SMB_VR");
    if (!env) env = getenv("LM_VR");
    if (!env) env = getenv("NF_VR");
    g_vr = env ? atoi(env) : 0;
    g_dollhouse.scale = 1.0f;
    settings_load();
    pose_id(&g_vrs.head);
    pose_id(&g_vrs.hand);
    pose_id(&g_vrs.off);
    pose_id(&g_vrs.held);
    pose_id(&g_vrs.off_held);
    g_vrs.eye_x[0] = -0.032f;
    g_vrs.eye_x[1] =  0.032f;
    for (int i = 0; i < 2; i++) {
        g_vrs.fov[i] = (Fov){ 0.9f, 0.9f, 0.9f, 0.9f };
    }
    g_dollhouse.p[0] = 0.0f;
    g_dollhouse.p[1] = 0.0f;
    g_dollhouse.p[2] = 0.0f;
    g_dollhouse.yaw = 0.0f;
    const char *mode = getenv("SMB_VIEW");
    if (!mode) mode = getenv("LM_VIEW");
    if (mode) {
        if (!strcmp(mode, "dollhouse") || !strcmp(mode, "float")) g_set[S_VIEW] = VIEW_DOLLHOUSE;
        else if (!strcmp(mode, "window")) g_set[S_VIEW] = VIEW_WINDOW;
        else if (!strcmp(mode, "screen")) g_set[S_VIEW] = VIEW_SCREEN;
        else if (!strcmp(mode, "vr")) g_set[S_VIEW] = VIEW_VR;
    }
    const char *cam = getenv("SMB_CAM");
    if (cam) {
        if (!strcmp(cam, "follow")) g_set[S_CAM] = 1;
        else if (!strcmp(cam, "stationary") || !strcmp(cam, "static")) g_set[S_CAM] = 0;
    }
    const char *hud = getenv("SMB_HUD");
    if (hud) {
        if (!strcmp(hud, "windows") || !strcmp(hud, "cards")) g_set[S_HUD] = 0;
        else if (!strcmp(hud, "panel")) g_set[S_HUD] = 1;
        else if (!strcmp(hud, "head")) g_set[S_HUD] = 2;
    }
    const char *bg = getenv("SMB_BG");
    if (bg) g_set[S_BG] = atoi(bg) ? 1 : 0;
    if (g_vr) {
        printf("[smb-ar] initialized view=%d cam=%d tilt=%d scale=%.2f bg=%d\n",
               settings_value(S_VIEW), settings_value(S_CAM), settings_value(S_TILT), g_dollhouse.scale, settings_value(S_BG));
    }
}

void vr_field(void) {
    if (!g_vr) return;
    play_track();
}

int vr_stereo(void) {
    if (!g_vr) return 0;
    int m = settings_value(S_VIEW);
    if (m == VIEW_SCREEN) return 0;
    /* Menus & logos stay on a crisp floating cinema panel in passthrough;
     * 3D Main Game & Minigames pop immediately into full stereo AR/VR! */
    if (!smb_in_game()) return 0;
    return (m == VIEW_DOLLHOUSE || m == VIEW_WINDOW || m == VIEW_VR);
}

int vr_playing(void) { return g_vr; }
int vr_cutscene(void) { return 0; }

int vr_passthrough(void) {
    if (!g_vr) return 0;
    if (settings_value(S_VIEW) == VIEW_VR && smb_in_game()) return 0;
    return settings_value(S_PASSTHROUGH) != 0;
}

void dollhouse_recentre(const Pose *head) {
    float fwd[3] = { -head->m[2][0], 0.0f, -head->m[2][2] };
    float len = sqrtf(fwd[0] * fwd[0] + fwd[2] * fwd[2]);
    if (len < 1e-4f) { fwd[0] = 0; fwd[2] = -1; } else { fwd[0] /= len; fwd[2] /= len; }
    g_dollhouse.p[0] = head->p[0];
    g_dollhouse.p[1] = head->p[1];
    g_dollhouse.p[2] = head->p[2];
    g_dollhouse.yaw = atan2f(-fwd[0], -fwd[2]);
}

/* Compute anchor-space tray (roll_rad, pitch_rad) from a hand's current Pose relative to
 * its stored local up-vector at grab start. Works identically for ANY starting hand angle! */
static void hand_tilt_angles(const Pose *h_anchor, const float up_local[3], float *roll_rad, float *pitch_rad) {
    float u[3];
    for (int i = 0; i < 3; i++) {
        u[i] = up_local[0] * h_anchor->m[0][i]
             + up_local[1] * h_anchor->m[1][i]
             + up_local[2] * h_anchor->m[2][i];
    }
    float uy = u[1] > 0.15f ? u[1] : 0.15f;
    *roll_rad  = atan2f( u[0], uy); /* +roll = right edge tips down */
    *pitch_rad = atan2f(-u[2], uy); /* +pitch = far (-Z) edge tips down */
}

static void record_hand_up0(const Pose *h_anchor, float up_local[3]) {
    /* Hand-local vector that points straight anchor-up (0, 1, 0) at grab moment */
    up_local[0] = h_anchor->m[0][1];
    up_local[1] = h_anchor->m[1][1];
    up_local[2] = h_anchor->m[2][1];
}

static float apply_deadzone(float rad, float max_rad, float dz_rad) {
    float a = fabsf(rad);
    if (a <= dz_rad) return 0.0f;
    float s = (a - dz_rad) / (max_rad - dz_rad);
    if (s > 1.0f) s = 1.0f;
    return rad < 0.0f ? -s : s;
}

void dollhouse_update(const VrInput *in) {
    if (s_recentre_pending || in->recentre) {
        dollhouse_recentre(&in->head);
        s_recentre_pending = 0;
    }
    int m = settings_value(S_VIEW);
    int tilt_mode = settings_value(S_TILT); /* 0=Hand+Stick, 1=Stick Only, 2=Hand Only */
    /* Pikmin AR: Grip does not tilt the diorama; Right Grip maps to GameCube Z (camera zoom). */
    (void)tilt_mode;
    int allow_hand_tilt = 0;

    if (m != VIEW_DOLLHOUSE && m != VIEW_WINDOW) {
        g_dollhouse.grabbing = 0;
        g_dollhouse.tilting = 0;
        g_dollhouse.tilt_raw_x = g_dollhouse.tilt_raw_y = 0.0f;
        s_pinch_scaling = 0;
        return;
    }

    float g0 = in->squeeze[0], g1 = in->squeeze[1];
    float t0 = in->trigger[0], t1 = in->trigger[1];

    /* ---- 1. Stage Repositioning / Yaw Rotation / Pinch-Scale ----
     * When Hand-Tilt is active (Hand+Stick or Hand Only): BOTH TRIGGERS move/spin/scale the stage
     * so Grips are dedicated to instant, rock-steady grabbing & tilting without accidentally dragging the stage!
     * When in Stick-Only mode (or in menus): Grips move/spin/scale the stage. */
    int both_move = allow_hand_tilt ? (t0 > 0.5f && t1 > 0.5f) : (g0 > 0.5f && g1 > 0.5f);
    if (both_move) {
        g_dollhouse.tilting = 0;
        g_dollhouse.tilt_raw_x = g_dollhouse.tilt_raw_y = 0.0f;
        float dx = in->hand[1].p[0] - in->hand[0].p[0];
        float dy = in->hand[1].p[1] - in->hand[0].p[1];
        float dz = in->hand[1].p[2] - in->hand[0].p[2];
        float d = sqrtf(dx * dx + dy * dy + dz * dz);
        float mid[3] = {
            0.5f * (in->hand[0].p[0] + in->hand[1].p[0]),
            0.5f * (in->hand[0].p[1] + in->hand[1].p[1]),
            0.5f * (in->hand[0].p[2] + in->hand[1].p[2]),
        };
        float ang = atan2f(dz, dx);
        float stage_z = (m == VIEW_DOLLHOUSE) ? -0.78f : -1.60f;
        if (!s_pinch_scaling) {
            s_prev_grip_dist = d;
            memcpy(s_move_mid0, mid, sizeof mid);
            float c0 = cosf(g_dollhouse.yaw), s0 = sinf(g_dollhouse.yaw);
            s_move_p0[0] = g_dollhouse.p[0] + s0 * stage_z;
            s_move_p0[1] = g_dollhouse.p[1];
            s_move_p0[2] = g_dollhouse.p[2] + c0 * stage_z;
            s_move_yaw0 = g_dollhouse.yaw;
            s_move_ang0 = ang;
            s_pinch_scaling = 1;
            platform_haptic(0, 0.18f, 15);
            platform_haptic(1, 0.18f, 15);
        } else {
            if (s_prev_grip_dist > 0.04f && d > 0.04f) {
                g_dollhouse.scale = clampf_vr(g_dollhouse.scale * (d / s_prev_grip_dist), 0.35f, 3.0f);
                s_prev_grip_dist = d;
            }
            float new_yaw = s_move_yaw0 - (ang - s_move_ang0);
            g_dollhouse.yaw = new_yaw;
            float cx = s_move_p0[0] + (mid[0] - s_move_mid0[0]);
            float cy = s_move_p0[1] + (mid[1] - s_move_mid0[1]);
            float cz = s_move_p0[2] + (mid[2] - s_move_mid0[2]);
            float c1 = cosf(new_yaw), s1 = sinf(new_yaw);
            g_dollhouse.p[0] = cx - s1 * stage_z;
            g_dollhouse.p[1] = cy;
            g_dollhouse.p[2] = cz - c1 * stage_z;
        }
        g_dollhouse.grabbing = 1;
        return;
    }
    s_pinch_scaling = 0;

    /* ---- 2. Physical Hand-Grab Stage Tilting (1-Hand Wrist OR 2-Hand Tray!) ---- */
    if (allow_hand_tilt) {
        g_dollhouse.grabbing = 0;
        Centre anchor = { { g_dollhouse.p[0], g_dollhouse.p[1], g_dollhouse.p[2] }, g_dollhouse.yaw };
        Pose h0 = play_tracked(&anchor, &in->hand[0]);
        Pose h1 = play_tracked(&anchor, &in->hand[1]);
        int want_mode = (g0 > 0.45f && g1 > 0.45f) ? 2 : (g1 > 0.45f || g0 > 0.45f) ? 1 : 0;
        int want_hand = g1 > 0.45f ? 1 : 0;

        if (want_mode == 0) {
            g_dollhouse.tilting = 0;
            g_dollhouse.tilt_raw_x = 0.0f;
            g_dollhouse.tilt_raw_y = 0.0f;
            return;
        }

        float max_rad = (float)settings_value(S_SENS) * (3.14159265f / 180.0f);
        float dz_rad  = 2.0f * (3.14159265f / 180.0f);

        if (want_mode == 2) {
            /* Two-hand wooden-labyrinth tray tilt! */
            if (g_dollhouse.tilting != 2) {
                g_dollhouse.tilting = 2;
                record_hand_up0(&h0, g_dollhouse.tilt_up0[0]);
                record_hand_up0(&h1, g_dollhouse.tilt_up0[1]);
                g_dollhouse.tray_dy0 = h0.p[1] - h1.p[1];
                platform_haptic(0, 0.22f, 16);
                platform_haptic(1, 0.22f, 16);
            }
            float span = sqrtf((h1.p[0] - h0.p[0]) * (h1.p[0] - h0.p[0]) +
                               (h1.p[2] - h0.p[2]) * (h1.p[2] - h0.p[2]));
            if (span < 0.16f) span = 0.16f;
            /* Lifting left hand higher than right hand tips the right edge DOWN (+roll). */
            float roll_tray = atan2f((h0.p[1] - h1.p[1]) - g_dollhouse.tray_dy0, span);
            float r0, p0, r1, p1;
            hand_tilt_angles(&h0, g_dollhouse.tilt_up0[0], &r0, &p0);
            hand_tilt_angles(&h1, g_dollhouse.tilt_up0[1], &r1, &p1);
            float roll_rad  = 0.70f * roll_tray + 0.15f * (r0 + r1);
            float pitch_rad = 0.50f * (p0 + p1);
            g_dollhouse.tilt_raw_x = apply_deadzone(roll_rad,  max_rad, dz_rad);
            g_dollhouse.tilt_raw_y = apply_deadzone(pitch_rad, max_rad, dz_rad);
        } else {
            /* Single-hand grab & wrist tilt! */
            const Pose *hp = want_hand ? &h1 : &h0;
            if (g_dollhouse.tilting != 1 || g_dollhouse.tilt_hand != want_hand) {
                g_dollhouse.tilting = 1;
                g_dollhouse.tilt_hand = want_hand;
                record_hand_up0(hp, g_dollhouse.tilt_up0[want_hand]);
                platform_haptic(want_hand, 0.22f, 16);
            }
            float roll_rad, pitch_rad;
            hand_tilt_angles(hp, g_dollhouse.tilt_up0[want_hand], &roll_rad, &pitch_rad);
            g_dollhouse.tilt_raw_x = apply_deadzone(roll_rad,  max_rad, dz_rad);
            g_dollhouse.tilt_raw_y = apply_deadzone(pitch_rad, max_rad, dz_rad);
        }
        return;
    }

    /* ---- 3. Stick-Only Mode / Menus: Single-Hand Grip Moves & Spins Anchor ---- */
    g_dollhouse.tilting = 0;
    g_dollhouse.tilt_raw_x = g_dollhouse.tilt_raw_y = 0.0f;
    int want = g1 > 0.5f ? 1 : (g0 > 0.5f ? 0 : -1);
    float stage_z = (m == VIEW_DOLLHOUSE) ? -0.78f : -1.60f;
    if (want >= 0 && !g_dollhouse.grabbing) {
        g_dollhouse.grabbing = 1;
        g_dollhouse.grab_hand = want;
        float c0 = cosf(g_dollhouse.yaw), s0 = sinf(g_dollhouse.yaw);
        float cx = g_dollhouse.p[0] + s0 * stage_z;
        float cy = g_dollhouse.p[1];
        float cz = g_dollhouse.p[2] + c0 * stage_z;
        g_dollhouse.grab_off[0] = cx - in->hand[want].p[0];
        g_dollhouse.grab_off[1] = cy - in->hand[want].p[1];
        g_dollhouse.grab_off[2] = cz - in->hand[want].p[2];
        g_dollhouse.grab_yaw_base = g_dollhouse.yaw;
        g_dollhouse.grab_hand_yaw = atan2f(-in->hand[want].m[2][0], -in->hand[want].m[2][2]);
    } else if (want < 0) {
        g_dollhouse.grabbing = 0;
    } else {
        int h = g_dollhouse.grab_hand;
        float hy = atan2f(-in->hand[h].m[2][0], -in->hand[h].m[2][2]);
        float new_yaw = g_dollhouse.grab_yaw_base + (hy - g_dollhouse.grab_hand_yaw);
        g_dollhouse.yaw = new_yaw;
        float cx = in->hand[h].p[0] + g_dollhouse.grab_off[0];
        float cy = in->hand[h].p[1] + g_dollhouse.grab_off[1];
        float cz = in->hand[h].p[2] + g_dollhouse.grab_off[2];
        float c1 = cosf(new_yaw), s1 = sinf(new_yaw);
        g_dollhouse.p[0] = cx - s1 * stage_z;
        g_dollhouse.p[1] = cy;
        g_dollhouse.p[2] = cz - c1 * stage_z;
    }
}

void play_recentre(void) { s_recentre_pending = 1; g_pointer.has_focus = 0; }
Centre play_centre(void) { return s_centre; }
int play_hand(void) { return settings_value(S_HAND) ? 1 : 0; }

Pose play_tracked(const Centre *c, const Pose *raw) {
    Pose out = *raw;
    float cy = cosf(-c->yaw), sy = sinf(-c->yaw);
    float dx = raw->p[0] - c->p[0], dy = raw->p[1] - c->p[1], dz = raw->p[2] - c->p[2];
    out.p[0] = cy * dx + sy * dz;
    out.p[1] = dy;
    out.p[2] = -sy * dx + cy * dz;
    for (int i = 0; i < 3; i++) {
        float rx = raw->m[i][0], rz = raw->m[i][2];
        out.m[i][0] = cy * rx + sy * rz;
        out.m[i][2] = -sy * rx + cy * rz;
    }
    return out;
}

static u32 s_field;
static VrInput s_last_in;
static int s_prev_menu_both;

void play_track(void) {
    VrInput in;
    memset(&in, 0, sizeof in);
    pose_id(&in.head);
    pose_id(&in.hand[0]);
    pose_id(&in.hand[1]);
    platform_input(&in, ++s_field);
    s_last_in = in;

    /* Both stick clicks toggle the Super Monkey Ball AR settings board */
    int both = (in.buttons & T_STICK0) && (in.buttons & T_STICK1);
    if (both && !s_prev_menu_both) settings_open(g_settings_open ? PAGE_CLOSED : PAGE_MAIN);
    s_prev_menu_both = both;

    if (g_settings_open) {
        settings_input(&in);
        g_dollhouse.tilting = 0;
        g_dollhouse.tilt_raw_x = g_dollhouse.tilt_raw_y = 0.0f;
    } else {
        dollhouse_update(&in);
    }

    /* Update smoothed visual tilt from whichever control is currently active (Hand OR Thumbstick!) */
    float target_tx = 0.0f, target_ty = 0.0f;
    if (smb_in_active_play() && !g_settings_open) {
        int tilt_mode = settings_value(S_TILT);
        if (g_dollhouse.tilting && tilt_mode != 1) {
            target_tx = g_dollhouse.tilt_raw_x;
            target_ty = g_dollhouse.tilt_raw_y;
        } else if (tilt_mode != 2) {
            float sx = in.stick[0][0], sy = in.stick[0][1];
            if (fabsf(sx) > 0.08f) target_tx = clampf_vr(sx, -1.0f, 1.0f);
            if (fabsf(sy) > 0.08f) target_ty = clampf_vr(sy, -1.0f, 1.0f);
        }
    }
    g_dollhouse.tilt_x += (target_tx - g_dollhouse.tilt_x) * 0.35f;
    g_dollhouse.tilt_y += (target_ty - g_dollhouse.tilt_y) * 0.35f;

    s_centre.p[0] = g_dollhouse.p[0];
    s_centre.p[1] = g_dollhouse.p[1];
    s_centre.p[2] = g_dollhouse.p[2];
    s_centre.yaw = g_dollhouse.yaw;
    mat_yaw(g_dollhouse.yaw, g_base_m);

    g_vrs.head = play_tracked(&s_centre, &in.head);
    int h = play_hand();
    g_vrs.hand = g_vrs.held = play_tracked(&s_centre, &in.hand[h]);
    g_vrs.off = g_vrs.off_held = play_tracked(&s_centre, &in.hand[1 - h]);
    g_vrs.trig = in.trigger[h];
    g_vrs.off_trig = in.trigger[1 - h];
    g_vrs.grip = in.squeeze[h];
    g_vrs.off_grip = in.squeeze[1 - h];

    /* Update Pikmin AR dominant-hand laser pointer intersection with the floating terrarium. */
    g_pointer.active = 0;
    int vm = settings_value(S_VIEW);
    if (settings_value(S_TILT) == 0 && !g_settings_open && !g_dollhouse.grabbing
        && smb_in_game() && (vm == VIEW_DOLLHOUSE || vm == VIEW_WINDOW)) {
        float olimar[3];
        if (smb_ball_pos(olimar)) {
            float wf[3];
            if (g_pointer.has_focus) {
                memcpy(wf, g_pointer.world_focus, sizeof wf);
            } else {
                memcpy(wf, olimar, sizeof wf);
            }
            float st_yaw = g_dollhouse.stage_yaw;
            if (!g_dollhouse.has_stage_yaw) smb_cam_yaw(&st_yaw);

            float u_scale = g_dollhouse.scale > 0.05f ? g_dollhouse.scale : 1.0f;
            float s = (vm == VIEW_DOLLHOUSE) ? (0.0014f * u_scale) : (0.0018f * u_scale);
            float table[3] = {
                0.0f,
                (vm == VIEW_DOLLHOUSE) ? -0.34f : -0.05f,
                (vm == VIEW_DOLLHOUSE) ? -0.82f : -1.85f
            };
            float plane_y = table[1] + s * (olimar[1] - wf[1]);
            const float *O = g_vrs.hand.p;
            float D[3] = { -g_vrs.hand.m[2][0], -g_vrs.hand.m[2][1], -g_vrs.hand.m[2][2] };
            if (fabsf(D[1]) > 0.03f) {
                float t = (plane_y - O[1]) / D[1];
                if (t > 0.06f && t < 3.00f) {
                    float hx = O[0] + t * D[0];
                    float hz = O[2] + t * D[2];
                    float tx = hx - table[0], tz = hz - table[2];
                    float max_box = 1.25f * u_scale;
                    if (fabsf(tx) <= max_box && fabsf(tz) <= max_box) {
                        /* Invert V_anchor = table + s * R_yaw(-stage_yaw) * (V_world - world_focus) */
                        float rx = tx / s, rz = tz / s;
                        float cy = cosf(-st_yaw), sy = sinf(-st_yaw);
                        float wx = wf[0] + (cy * rx - sy * rz);
                        float wz = wf[2] + (sy * rx + cy * rz);
                        float dx = wx - olimar[0], dz = wz - olimar[2];
                        float dist = sqrtf(dx * dx + dz * dz);
                        const float max_r = 260.0f;
                        if (dist > max_r && dist > 1e-3f) {
                            float k = max_r / dist;
                            dx *= k; dz *= k; dist = max_r;
                        }
                        /* Re-project clamped world point back into tracking space for exact reticle dot */
                        float cwx = olimar[0] + dx - wf[0];
                        float cwz = olimar[2] + dz - wf[2];
                        g_pointer.origin[0] = O[0];
                        g_pointer.origin[1] = O[1];
                        g_pointer.origin[2] = O[2];
                        g_pointer.hit[0] = table[0] + s * ( cy * cwx + sy * cwz);
                        g_pointer.hit[1] = plane_y + 0.004f;
                        g_pointer.hit[2] = table[2] + s * (-sy * cwx + cy * cwz);
                        g_pointer.gc_dx = dx;
                        g_pointer.gc_dz = dz;
                        g_pointer.gc_dist = dist;
                        g_pointer.gc_yaw = (dist > 1.0f) ? atan2f(dx, dz) : 0.0f;
                        g_pointer.action = (in.buttons & T_B) ? 2 : ((in.buttons & T_A) ? 1 : 0);
                        g_pointer.active = 1;
                    }
                }
            }
        }
    }
}

void play_pad(Pad *p, u32 field) {
    (void)field;
    if (!g_vr || g_settings_open) {
        if (g_settings_open) memset(p, 0, sizeof *p);
        return;
    }
    const VrInput *in = &s_last_in;
    u16 b = 0;
    if (in->buttons & T_A) b |= 0x0100;       /* A */
    if (in->buttons & T_B) b |= 0x0200;       /* B (Cancel / Zoom Map) */
    if (in->buttons & T_X) b |= 0x0400;       /* X */
    if (in->buttons & T_Y) b |= 0x0800;       /* Y */
    if (in->buttons & T_MENU) b |= 0x1000;    /* Start / Pause */
    /* Avoid sending L/R trigger clicks while using both triggers to move/scale the floating stage */
    if (!g_dollhouse.grabbing) {
        if (in->trigger[1] > 0.6f) b |= 0x0020;   /* R */
        if (in->trigger[0] > 0.6f) b |= 0x0040;   /* L */
    }
    if (!g_dollhouse.grabbing && in->squeeze[1] > 0.6f) b |= 0x0010; /* Z (Pikmin camera angle/zoom) */
    p->buttons |= b;

    int tilt_mode = settings_value(S_TILT); /* 0=Hand+Stick, 1=Stick Only, 2=Hand Only */
    int in_game = smb_in_game();

    float out_sx = 0.0f, out_sy = 0.0f;
    int have_tilt = 0;
    if (in_game && g_dollhouse.tilting && tilt_mode != 1) {
        /* Physical hand-grab tilt drives the GameCube analog control stick! */
        out_sx = clampf_vr(g_dollhouse.tilt_raw_x, -1.0f, 1.0f);
        out_sy = clampf_vr(g_dollhouse.tilt_raw_y, -1.0f, 1.0f);
        have_tilt = 1;
        /* Gentle tactile edge feedback when reaching full stage tilt */
        float mag = sqrtf(out_sx * out_sx + out_sy * out_sy);
        if (mag > 0.92f) {
            if (g_dollhouse.tilting == 2) {
                platform_haptic(0, 0.14f, 20);
                platform_haptic(1, 0.14f, 20);
            } else {
                platform_haptic(g_dollhouse.tilt_hand, 0.14f, 20);
            }
        }
    } else if (!in_game || tilt_mode != 2) {
        /* Classic Left Thumbstick (always active in menus, and in gameplay unless Hand Only) */
        float sx = in->stick[0][0], sy = in->stick[0][1];
        if (fabsf(sx) > 0.08f) { out_sx = clampf_vr(sx, -1.0f, 1.0f); have_tilt = 1; }
        if (fabsf(sy) > 0.08f) { out_sy = clampf_vr(sy, -1.0f, 1.0f); have_tilt = 1; }
    }

    if (have_tilt) {
        /* In Floating AR, rotate tilt from our rock-solid stage frame into SMB's internal camera frame
         * so gravity ALWAYS aligns 1:1 with the physical floating stage even if SMB's camera turns! */
        float cam_yaw = 0.0f;
        if (in_game && settings_value(S_VIEW) == VIEW_DOLLHOUSE && g_dollhouse.has_stage_yaw && smb_cam_yaw(&cam_yaw)) {
            float d = g_dollhouse.stage_yaw - cam_yaw;
            float cd = cosf(d), sd = sinf(d);
            float gx = cd * out_sx - sd * out_sy;
            float gy = sd * out_sx + cd * out_sy;
            out_sx = clampf_vr(gx, -1.0f, 1.0f);
            out_sy = clampf_vr(gy, -1.0f, 1.0f);
        }
        p->sx = (u8)(128 + (int)lrintf(out_sx * 100.0f));
        p->sy = (u8)(128 + (int)lrintf(out_sy * 100.0f));
    }

    /* Right stick maps to GameCube C-stick (camera pan / menus) */
    float cx = in->stick[1][0], cy = in->stick[1][1];
    if (fabsf(cx) > 0.08f) p->cx = (u8)(128 + (int)lrintf(clampf_vr(cx, -1.0f, 1.0f) * 100.0f));
    if (fabsf(cy) > 0.08f) p->cy = (u8)(128 + (int)lrintf(clampf_vr(cy, -1.0f, 1.0f) * 100.0f));
    if (!g_dollhouse.grabbing) {
        p->r = (u8)(in->trigger[1] * 255.0f);
        p->l = (u8)(in->trigger[0] * 255.0f);
    }
}

/* Unused Nightfire hand/weapon stubs */
int hands_weapon(void) { return -1; }
int hands_dual(void) { return 0; }
int hands_watch_laser(void) { return 0; }
int hands_at_watch(void) { return 0; }
int hands_has_scope(void) { return 0; }
int hands_scoping(void) { return 0; }
int hands_camera_viewfinder(void) { return 0; }
float hands_camera_zoom(void) { return 1.0f; }
int hands_gadget_open(void) { return 0; }
int hands_manual_reload(void) { return 0; }
int hands_has_reserve(u32 data) { (void)data; return 0; }
void hands_barrel(int off, float *from, float *along) { (void)off; memset(from, 0, 12); along[0] = 0; along[1] = 0; along[2] = -1; }
void hands_track(void) {}
void hands_scope(Scope *s) { (void)s; }
void hands_draw(Blob *ui) { (void)ui; }
