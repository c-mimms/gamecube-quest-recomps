/* Luigi's Mansion AR / VR runtime: Dollhouse AR, 3D AR Window, Floating Screen, Full VR. */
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

static int s_recentre_pending = 1;
static Centre s_centre;
static float s_prev_grip_dist;
static int s_pinch_scaling;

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
    const char *env = getenv("LM_VR");
    if (!env) env = getenv("NF_VR");
    g_vr = env ? atoi(env) : 0;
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
    g_dollhouse.p[1] = -0.25f;
    g_dollhouse.p[2] = -0.85f;
    g_dollhouse.yaw = 0.0f;
    g_dollhouse.scale = 1.0f;
    const char *mode = getenv("LM_VIEW");
    if (mode) {
        if (!strcmp(mode, "dollhouse")) g_set[S_VIEW] = VIEW_DOLLHOUSE;
        else if (!strcmp(mode, "window")) g_set[S_VIEW] = VIEW_WINDOW;
        else if (!strcmp(mode, "screen")) g_set[S_VIEW] = VIEW_SCREEN;
        else if (!strcmp(mode, "vr")) g_set[S_VIEW] = VIEW_VR;
    }
    if (g_vr) {
        printf("[lm-vr] initialized mode=%d\n", g_set[S_VIEW]);
    }
}

void vr_field(void) {
    if (!g_vr) return;
    play_track();
}

int vr_stereo(void) {
    if (!g_vr) return 0;
    int m = settings_value(S_VIEW);
    return (m == VIEW_DOLLHOUSE || m == VIEW_WINDOW || m == VIEW_VR);
}

int vr_playing(void) { return g_vr; }
int vr_cutscene(void) { return 0; }

int vr_passthrough(void) {
    if (!g_vr) return 0;
    if (settings_value(S_VIEW) == VIEW_VR) return 0;
    return settings_value(S_PASSTHROUGH) != 0;
}

void dollhouse_recentre(const Pose *head) {
    float fwd[3] = { -head->m[2][0], 0.0f, -head->m[2][2] };
    float len = sqrtf(fwd[0] * fwd[0] + fwd[2] * fwd[2]);
    if (len < 1e-4f) { fwd[0] = 0; fwd[2] = -1; } else { fwd[0] /= len; fwd[2] /= len; }
    /* Anchor the coordinate origin right at the player's current eye position and facing yaw.
     * That way L->head = identity stays rock-solid in the real room across all frames/cutscenes:
     * looking around or leaning never glues the window or cutscenes to your face. */
    g_dollhouse.p[0] = head->p[0];
    g_dollhouse.p[1] = head->p[1];
    g_dollhouse.p[2] = head->p[2];
    g_dollhouse.yaw = atan2f(-fwd[0], -fwd[2]);
}

void dollhouse_update(const VrInput *in) {
    if (s_recentre_pending || in->recentre) {
        dollhouse_recentre(&in->head);
        s_recentre_pending = 0;
    }
    int m = settings_value(S_VIEW);
    if (m != VIEW_DOLLHOUSE && m != VIEW_WINDOW) {
        g_dollhouse.grabbing = 0;
        s_pinch_scaling = 0;
        return;
    }
    float g0 = in->squeeze[0], g1 = in->squeeze[1];
    /* Two-hand squeeze scales smoothly between 0.25x and 4.0x */
    if (g0 > 0.5f && g1 > 0.5f) {
        float dx = in->hand[1].p[0] - in->hand[0].p[0];
        float dy = in->hand[1].p[1] - in->hand[0].p[1];
        float dz = in->hand[1].p[2] - in->hand[0].p[2];
        float d = sqrtf(dx * dx + dy * dy + dz * dz);
        if (s_pinch_scaling && s_prev_grip_dist > 0.04f && d > 0.04f) {
            float ratio = d / s_prev_grip_dist;
            g_dollhouse.scale *= ratio;
            if (g_dollhouse.scale < 0.25f) g_dollhouse.scale = 0.25f;
            if (g_dollhouse.scale > 4.0f) g_dollhouse.scale = 4.0f;
        }
        s_prev_grip_dist = d;
        s_pinch_scaling = 1;
        g_dollhouse.grabbing = 0;
        return;
    }
    s_pinch_scaling = 0;

    /* Single-hand squeeze moves and rotates the dollhouse/window around its stage center (lazy Susan). */
    int want = g1 > 0.5f ? 1 : (g0 > 0.5f ? 0 : -1);
    float stage_z = (m == VIEW_DOLLHOUSE) ? -0.95f : -1.60f;
    if (want >= 0 && !g_dollhouse.grabbing) {
        g_dollhouse.grabbing = 1;
        g_dollhouse.grab_hand = want;
        /* Record vector from hand to the visual stage center so rotation pivots around the diorama! */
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
        float dyaw = hy - g_dollhouse.grab_hand_yaw;
        float new_yaw = g_dollhouse.grab_yaw_base + dyaw;
        g_dollhouse.yaw = new_yaw;
        /* Keep the stage center locked to the hand offset while spinning in place around it. */
        float cx = in->hand[h].p[0] + g_dollhouse.grab_off[0];
        float cy = in->hand[h].p[1] + g_dollhouse.grab_off[1];
        float cz = in->hand[h].p[2] + g_dollhouse.grab_off[2];
        float c1 = cosf(new_yaw), s1 = sinf(new_yaw);
        g_dollhouse.p[0] = cx - s1 * stage_z;
        g_dollhouse.p[1] = cy;
        g_dollhouse.p[2] = cz - c1 * stage_z;
    }
}

void play_recentre(void) { s_recentre_pending = 1; }
Centre play_centre(void) { return s_centre; }
int play_hand(void) { return settings_value(S_HAND) ? 1 : 0; }

Pose play_tracked(const Centre *c, const Pose *raw) {
    Pose out = *raw;
    float cy = cosf(-c->yaw), sy = sinf(-c->yaw);
    float dx = raw->p[0] - c->p[0], dy = raw->p[1] - c->p[1], dz = raw->p[2] - c->p[2];
    out.p[0] = cy * dx + sy * dz;
    out.p[1] = dy;
    out.p[2] = -sy * dx + cy * dz;
    /* Rotate the pose axes into the anchor's yaw frame so head rotation and parallax align. */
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

    /* Both stick clicks toggle the VR/AR settings board */
    int both = (in.buttons & T_STICK0) && (in.buttons & T_STICK1);
    if (both && !s_prev_menu_both) settings_open(g_settings_open ? PAGE_CLOSED : PAGE_MAIN);
    s_prev_menu_both = both;

    if (g_settings_open) {
        settings_input(&in);
    } else {
        dollhouse_update(&in);
    }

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
    if (in->buttons & T_B) b |= 0x0200;       /* B (Flashlight) */
    if (in->buttons & T_X) b |= 0x0400;       /* X (Game Boy Horror) */
    if (in->buttons & T_Y) b |= 0x0800;       /* Y */
    if (in->buttons & T_MENU) b |= 0x1000;    /* Start */
    if (in->trigger[1] > 0.5f) b |= 0x0040;   /* Right trigger -> Poltergust vacuum (suck) */
    if (in->trigger[0] > 0.5f) b |= 0x0020;   /* Left trigger  -> Poltergust blow (elemental) */
    /* Hold Y + B together to rapidly auto-skip dialogue and skippable cutscenes! */
    if ((in->buttons & (T_Y | T_B)) == (T_Y | T_B)) {
        if ((field & 3u) == 0) b |= 0x0100 | 0x1000; /* Rapid A + Start */
    }
    p->buttons |= b;
    float sx = in->stick[0][0], sy = in->stick[0][1];
    float cx = in->stick[1][0], cy = in->stick[1][1];
    if (fabsf(sx) > 0.08f) p->sx = (u8)(128 + sx * 100);
    if (fabsf(sy) > 0.08f) p->sy = (u8)(128 + sy * 100);
    if (fabsf(cx) > 0.08f || fabsf(cy) > 0.08f) {
        p->cx = (u8)(128 + cx * 100);
        p->cy = (u8)(128 + cy * 100);
    } else if (settings_value(S_MOTION_AIM) && (in->trigger[1] > 0.25f || in->trigger[0] > 0.25f)) {
        /* Optional hand-aimed flashlight / Poltergust: map right-controller aim direction to C-stick! */
        float ax = -g_vrs.hand.m[2][0], ay = -g_vrs.hand.m[2][1];
        if (ax < -1.0f) ax = -1.0f; if (ax > 1.0f) ax = 1.0f;
        if (ay < -1.0f) ay = -1.0f; if (ay > 1.0f) ay = 1.0f;
        p->cx = (u8)(128 + ax * 100);
        p->cy = (u8)(128 + ay * 100);
    }
    p->l = (u8)(in->trigger[1] * 255.0f);     /* Right trigger -> Poltergust vacuum analog */
    p->r = (u8)(in->trigger[0] * 255.0f);     /* Left trigger  -> Poltergust blow analog */
    /* Tactile Poltergust / ghost-capture haptics */
    if (in->trigger[1] > 0.45f) {
        float pull = sqrtf(sx * sx + sy * sy);
        float amp = pull > 0.55f ? 0.50f : 0.16f;
        platform_haptic(1, amp, 30);
    } else if (in->trigger[0] > 0.45f) {
        platform_haptic(0, 0.16f, 30);
    }
}

/* Nightfire hand/weapon stubs (not used in Luigi's Mansion) */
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
