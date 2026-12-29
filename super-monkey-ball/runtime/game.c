/* Game-specific hooks & state readers for Super Monkey Ball (USA, GMBE8P). */
#include "host.h"
#include "vr.h"
#include "funcs.h"
#include <math.h>

/* gameMode (s16 at 0x802f1b92): 0=ADV/Title, 1=SEL/Menus, 2=GAME, 3=MINI, 4=OPTION */
int smb_game_mode(void) {
    return (int)(s16)rd16(0x802f1b92u);
}

/* gameSubmode (s16 at 0x802f1b8e): SMD_* enum */
int smb_game_submode(void) {
    return (int)(s16)rd16(0x802f1b8eu);
}

/* currStageId (s16 at 0x802f1f58) */
int smb_curr_stage(void) {
    return (int)(s16)rd16(0x802f1f58u);
}

/* Returns 1 when rendering an active 3D stage (Floating AR stereo);
 * returns 0 for menus, Continue?, Game Over, Name Entry, Result, and inset Goal Replay
 * so those render cleanly on the floating cinema panel. */
int smb_in_game(void) {
    int m = smb_game_mode();
    int s = smb_game_submode();
    if (m == 2) {
        /* 48..53 = READY/PLAY/GOAL, 56..59 = TIMEOVER/RINGOUT, 70..71 = BONUS_CLEAR, 74..75 = EXTRA_WAIT.
         * Excludes 54..55 (inset GOAL_REPLAY) and 61..69 / 72..73 / 76..86 (CONTINUE/GAME_OVER/RESULT) -> cinema panel. */
        return (s >= 48 && s <= 53) || (s >= 56 && s <= 59) || s == 70 || s == 71 || s == 74 || s == 75;
    }
    if (m == 3) {
        /* Minigames: keep gameplay in 3D, menu/commend/ranking on panel */
        return (s != 116 && s != 117 && s != 132 && s != 133 && s != 134 && s != 135);
    }
    return 0;
}

/* Returns 1 only during active ball control (SMD_GAME_PLAY_INIT=50, SMD_GAME_PLAY_MAIN=51, or minigames). */
int smb_in_active_play(void) {
    int m = smb_game_mode();
    if (m == 2) {
        int s = smb_game_submode();
        return (s == 50 || s == 51);
    }
    return (m == 3) && smb_in_game();
}

/* Main game ballInfo[0].pos lives at 0x80205e64 (3 floats: x, y, z in GC meters). */
int smb_ball_pos(float out[3]) {
    if (smb_game_mode() != 2) return 0;
    float x = rdf(0x80205e64u), y = rdf(0x80205e68u), z = rdf(0x80205e6cu);
    if (!isfinite(x) || !isfinite(y) || !isfinite(z)) return 0;
    if (fabsf(x) > 5000.0f || fabsf(y) > 5000.0f || fabsf(z) > 5000.0f) return 0;
    out[0] = x; out[1] = y; out[2] = z;
    return 1;
}

/* Authoritative 3x4 row-major world-to-eye view matrix from cameraInfo[0].viewMtx (0x801ef044). */
int smb_cam_view_mtx(float out[12]) {
    if (!smb_in_game()) return 0;
    float m[12];
    for (int i = 0; i < 12; i++) {
        m[i] = rdf(0x801ef044u + (u32)(4 * i));
        if (!isfinite(m[i])) return 0;
    }
    float l0 = m[0]*m[0] + m[1]*m[1] + m[2]*m[2];
    float l1 = m[4]*m[4] + m[5]*m[5] + m[6]*m[6];
    float l2 = m[8]*m[8] + m[9]*m[9] + m[10]*m[10];
    float d01 = m[0]*m[4] + m[1]*m[5] + m[2]*m[6];
    if (fabsf(l0 - 1.0f) > 0.05f || fabsf(l1 - 1.0f) > 0.05f || fabsf(l2 - 1.0f) > 0.05f || fabsf(d01) > 0.05f) return 0;
    for (int i = 0; i < 12; i++) out[i] = m[i];
    return 1;
}

/* cameraInfo[0].eye at 0x801eef00, lookAt at 0x801eef0c.
 * Returns yaw (radians) of the camera's forward vector in GC world XZ so rotating by -yaw
 * aligns course-forward with -Z (straight away from the player). */
int smb_cam_yaw(float *yaw_out) {
    if (smb_game_mode() != 2) return 0;
    float ex = rdf(0x801eef00u), ez = rdf(0x801eef08u);
    float lx = rdf(0x801eef0cu), lz = rdf(0x801eef14u);
    float dx = lx - ex, dz = lz - ez;
    if (!isfinite(dx) || !isfinite(dz) || dx * dx + dz * dz < 1e-4f) return 0;
    /* Forward vector (dx, dz) maps to (0, -1) when rotated around +Y by -yaw where yaw = atan2(-dx, -dz). */
    *yaw_out = atan2f(-dx, -dz);
    return 1;
}

static int valid_ptr(u32 p) {
    return p >= 0x80003000u && p < 0x817ff000u;
}

/* Computes exact playable stage center, radius, and start-facing yaw from decodedStageLzPtr (0x802f1f30). */
int smb_stage_info(float center[3], float *radius, float *start_yaw) {
    if (smb_game_mode() != 2) return 0;
    u32 lz = rd32(0x802f1f30u);
    if (!valid_ptr(lz)) return 0;
    u32 sp = rd32(lz + 16);
    if (!valid_ptr(sp)) return 0;

    float sx = rdf(sp + 0), sy = rdf(sp + 4), sz = rdf(sp + 8);
    if (!isfinite(sx) || !isfinite(sy) || !isfinite(sz)) return 0;
    if (fabsf(sx) > 5000.0f || fabsf(sy) > 5000.0f || fabsf(sz) > 5000.0f) return 0;

    float minx = sx, maxx = sx, miny = sy, maxy = sy, minz = sz, maxz = sz;
    float sum_gx = 0.0f, sum_gz = 0.0f;
    int goal_total = 0;

    u32 coll_n = rd32(lz + 8);
    u32 coll_p = rd32(lz + 12);
    if (coll_n > 128) coll_n = 128;
    if (valid_ptr(coll_p)) {
        for (u32 i = 0; i < coll_n; i++) {
            u32 ch = coll_p + i * 196u;
            if (!valid_ptr(ch + 192u)) break;
            /* Goals: count at +60, list at +64 (stride 20 bytes) */
            u32 gn = rd32(ch + 60), gp = rd32(ch + 64);
            if (gn > 32) gn = 32;
            if (gn && valid_ptr(gp)) {
                for (u32 g = 0; g < gn; g++) {
                    u32 a = gp + g * 20u;
                    float gx = rdf(a), gy = rdf(a + 4), gz = rdf(a + 8);
                    if (isfinite(gx) && isfinite(gy) && isfinite(gz) && fabsf(gx) < 2000.0f && fabsf(gz) < 2000.0f) {
                        if (gx < minx) minx = gx; if (gx > maxx) maxx = gx;
                        if (gy < miny) miny = gy; if (gy > maxy) maxy = gy;
                        if (gz < minz) minz = gz; if (gz > maxz) maxz = gz;
                        sum_gx += gx; sum_gz += gz; goal_total++;
                    }
                }
            }
            /* Bananas: count at +92, list at +96 (stride 16 bytes) */
            u32 bn = rd32(ch + 92), bp = rd32(ch + 96);
            if (bn > 256) bn = 256;
            if (bn && valid_ptr(bp)) {
                for (u32 b = 0; b < bn; b++) {
                    u32 a = bp + b * 16u;
                    float bx = rdf(a), by = rdf(a + 4), bz = rdf(a + 8);
                    if (isfinite(bx) && isfinite(by) && isfinite(bz) && fabsf(bx) < 2000.0f && fabsf(bz) < 2000.0f) {
                        if (bx < minx) minx = bx; if (bx > maxx) maxx = bx;
                        if (by < miny) miny = by; if (by > maxy) maxy = by;
                        if (bz < minz) minz = bz; if (bz > maxz) maxz = bz;
                    }
                }
            }
        }
    }

    center[0] = 0.5f * (minx + maxx);
    center[1] = 0.5f * (miny + maxy);
    center[2] = 0.5f * (minz + maxz);
    float rx = 0.5f * (maxx - minx) + 3.5f;
    float rz = 0.5f * (maxz - minz) + 3.5f;
    float r = rx > rz ? rx : rz;
    if (r < 8.0f) r = 8.0f;
    if (r > 60.0f) r = 60.0f;
    *radius = r;

    /* Start facing yaw: startPos.yrot in s16 GC angle (maps course-forward to -Z). */
    s16 yrot = (s16)rd16(sp + 14);
    float yaw = (float)yrot * (3.14159265f / 32768.0f);
    (void)sum_gx; (void)sum_gz; (void)goal_total;
    *start_yaw = yaw;
    return 1;
}

static int skip_frustum_cull_for_ar(void) {
    /* Disable GameCube camera-frustum culling & Z-fade across all stereo AR/VR modes
     * (Floating AR, 3D AR Window, Full VR) so nothing vanishes when the monkey turns away. */
    return g_vr && vr_stereo() && smb_in_game();
}

void hle_TestWorldSphereInFrustum(Cpu *c) {
    if (skip_frustum_cull_for_ar()) { c->r[3] = 1; return; }
    o_80020db4(c);
}

void hle_TestSphereInFrustum(Cpu *c) {
    if (skip_frustum_cull_for_ar()) { c->r[3] = 1; return; }
    o_80020eb4(c);
}

void hle_TestScaledSphereInFrustum(Cpu *c) {
    if (skip_frustum_cull_for_ar()) { c->r[3] = 1; return; }
    o_80020fd0(c);
}

/* Goal party-ball camera-Z fade (0x8006fcd0): fades to alpha=0 when behind GC camera. */
void hle_GoalBagCameraAlpha(Cpu *c) {
    if (skip_frustum_cull_for_ar()) { c->f[1] = 1.0; return; }
    o_8006fcd0(c);
}

/* Item/banana LOD selector (0x80069454): drops to lowest LOD when behind GC camera.
 * In AR/VR, always return LOD 0 (highest detail model) cleanly. */
void hle_ItemSelectLodModel(Cpu *c) {
    if (skip_frustum_cull_for_ar()) {
        u32 lod_list = rd32(c->r[3]);
        u32 gma = rd32(c->r[13] + (u32)(-25880));
        if (valid_ptr(lod_list) && valid_ptr(gma)) {
            u32 model_id = rd32(lod_list);
            u32 entries = rd32(gma + 8);
            if (valid_ptr(entries)) {
                c->r[3] = rd32(entries + (model_id << 3));
                return;
            }
        }
    }
    o_80069454(c);
}

static int skip_bg_for_ar(void) {
    return g_vr && vr_stereo() && vr_passthrough()
        && settings_value(S_VIEW) == VIEW_DOLLHOUSE
        && settings_value(S_BG) == 0
        && smb_in_game();
}

void hle_BgDrawSky(Cpu *c) {
    if (skip_bg_for_ar()) return;
    o_80054ff0(c);
}

void hle_BgDrawMain(Cpu *c) {
    if (skip_bg_for_ar()) return;
    o_80055028(c);
}
