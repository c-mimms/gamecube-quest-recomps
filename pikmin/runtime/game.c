/* Game-specific hooks & state readers for Pikmin (USA, GPIE01).
 * Addresses come directly from /dataDir/build.map on the Pikmin disc:
 *   gameflow    = 0x8039d718
 *   cameraMgr   = 0x803e7d58 (PcamCameraManager*)
 *   naviMgr     = 0x803e7da0 (NaviMgr*)
 *   mapMgr      = 0x803e7b80 (MapMgr*)
 *   playerState = 0x803e7bec (PlayerState*)
 */
#include "host.h"
#include "vr.h"
#include "funcs.h"
#include <math.h>

static int valid_ptr(u32 p) {
    return p >= 0x80003000u && p < 0x817ff000u;
}

/* Active gameplay when cameraMgr, naviMgr, and mapMgr are all live. */
int smb_game_mode(void) {
    u32 cm = rd32(0x803e7d58u);
    u32 nm = rd32(0x803e7da0u);
    u32 mm = rd32(0x803e7b80u);
    return (valid_ptr(cm) && valid_ptr(nm) && valid_ptr(mm)) ? 2 : 0;
}

int smb_game_submode(void) { return 0; }
int smb_curr_stage(void) { return 0; }

int smb_in_game(void) {
    return smb_game_mode() == 2;
}

int smb_in_active_play(void) {
    return smb_in_game();
}

/* Olimar's world position: naviMgr (+40 -> array -> [0] -> +148 Vector3f mPosition). */
int smb_ball_pos(float out[3]) {
    u32 nm = rd32(0x803e7da0u);
    if (!valid_ptr(nm)) return 0;
    u32 arr = rd32(nm + 40u);
    if (!valid_ptr(arr)) return 0;
    u32 navi = rd32(arr);
    if (!valid_ptr(navi)) return 0;
    float x = rdf(navi + 148u), y = rdf(navi + 152u), z = rdf(navi + 156u);
    if (!isfinite(x) || !isfinite(y) || !isfinite(z)) return 0;
    if (fabsf(x) > 50000.0f || fabsf(y) > 50000.0f || fabsf(z) > 50000.0f) return 0;
    out[0] = x; out[1] = y; out[2] = z;
    return 1;
}

/* Authoritative 3x4 row-major world-to-eye view matrix from
 * cameraMgr -> PcamCamera (+32) -> Camera (+4) -> mLookAtMtx (+480, 4x4 row-major). */
int smb_cam_view_mtx(float out[12]) {
    if (!smb_in_game()) return 0;
    u32 cm = rd32(0x803e7d58u);
    if (!valid_ptr(cm)) return 0;
    u32 pcam = rd32(cm + 32u);
    if (!valid_ptr(pcam)) return 0;
    u32 cam = rd32(pcam + 4u);
    if (!valid_ptr(cam)) return 0;
    float m[12];
    for (int i = 0; i < 12; i++) {
        m[i] = rdf(cam + 480u + (u32)(4 * i));
        if (!isfinite(m[i])) return 0;
    }
    float l0 = m[0]*m[0] + m[1]*m[1] + m[2]*m[2];
    float l1 = m[4]*m[4] + m[5]*m[5] + m[6]*m[6];
    float l2 = m[8]*m[8] + m[9]*m[9] + m[10]*m[10];
    float d01 = m[0]*m[4] + m[1]*m[5] + m[2]*m[6];
    if (fabsf(l0 - 1.0f) > 0.08f || fabsf(l1 - 1.0f) > 0.08f || fabsf(l2 - 1.0f) > 0.08f || fabsf(d01) > 0.08f) return 0;
    for (int i = 0; i < 12; i++) out[i] = m[i];
    return 1;
}

int smb_cam_yaw(float *yaw_out) {
    float m[12];
    if (!smb_cam_view_mtx(m)) return 0;
    /* Forward in world space is -row2 = (-m[8], -m[10]). */
    float dx = -m[8], dz = -m[10];
    if (dx * dx + dz * dz < 1e-4f) return 0;
    *yaw_out = atan2f(-dx, -dz);
    return 1;
}

int smb_stage_info(float center[3], float *radius, float *start_yaw) {
    (void)center; (void)radius; (void)start_yaw;
    return 0;
}

/* Disable ALL GameCube camera-frustum & grid culling across ALL stereo AR/VR modes
 * (Floating AR, 3D AR Window, Full VR) so Pikmin, creatures, terrain chunks, and particles
 * never vanish regardless of which way you look or where Olimar faces. */
static int skip_frustum_cull_for_ar(void) {
    return g_vr && vr_stereo();
}

/* CullFrustum::isPointVisible(Vector3f&, float) @ 0x80041564 */
void hle_CullFrustumIsPointVisible(Cpu *c) {
    if (skip_frustum_cull_for_ar()) { c->r[3] = 1; return; }
    o_80041564(c);
}

/* CullFrustum::updateViewPlanes(float, float, float, float) @ 0x8004258c
 * Zero mTotalPlanes (+0) and mActivePlanes (+4) in AR/VR so every inlined frustum-plane
 * loop across the entire Pikmin binary treats every bound box/sphere as visible. */
void hle_CullFrustumUpdateViewPlanes(Cpu *c) {
    u32 frustum = c->r[3];
    o_8004258c(c);
    if (skip_frustum_cull_for_ar() && valid_ptr(frustum)) {
        wr32(frustum + 0u, 0u);
        wr32(frustum + 4u, 0u);
    }
}

/* BaseShape::drawculled(Graphics&, Camera&, ShapeDynMaterials*) @ 0x8002fcd4
 * Redirect directly to BaseShape::drawshape @ 0x8003044c (identical signature). */
void hle_BaseShapeDrawCulled(Cpu *c) {
    if (skip_frustum_cull_for_ar()) { f_8003044c(c); return; }
    o_8002fcd4(c);
}

/* FastGrid::aiCulling() @ 0x80094190 — return 0 (NOT culled) in AR/VR. */
void hle_FastGridAiCulling(Cpu *c) {
    if (skip_frustum_cull_for_ar()) { c->r[3] = 0; return; }
    o_80094190(c);
}

/* FastGrid::aiCullingLarge(int) @ 0x80094338 — return 0 (NOT culled) in AR/VR. */
void hle_FastGridAiCullingLarge(Cpu *c) {
    if (skip_frustum_cull_for_ar()) { c->r[3] = 0; return; }
    o_80094338(c);
}

/* FastGrid::doCulling(const FastGrid&, float) @ 0x800943f0 — return 0 (NOT culled) in AR/VR. */
void hle_FastGridDoCulling(Cpu *c) {
    if (skip_frustum_cull_for_ar()) { c->r[3] = 0; return; }
    o_800943f0(c);
}

/* BTeki::cullableCenter(Creature&, float) @ 0x80146b08 — return 0 (NOT culled) in AR/VR. */
void hle_BTekiCullableCenter(Cpu *c) {
    if (skip_frustum_cull_for_ar()) { c->r[3] = 0; return; }
    o_80146b08(c);
}

/* BTeki::cullableSphere(Creature&, float) @ 0x80146b28 — return 0 (NOT culled) in AR/VR. */
void hle_BTekiCullableSphere(Cpu *c) {
    if (skip_frustum_cull_for_ar()) { c->r[3] = 0; return; }
    o_80146b28(c);
}

/* Jac_StopDemoSound @ 0x80019f20:
 * Prevents infinite hang in Jac_PrepareDemoSound (0x80019f60) / Jac_StartDemoSound (0x8001a000)
 * when a second cutscene triggers while stream slot 0 is still awaiting a 0x8b DSP stream callback. */
void hle_JacStopDemoSound(Cpu *c) {
    o_80019f20(c);
    wr32(c->r[13] + 11560u, 1u);
    wr32(c->r[13] + 11556u, 0u);
    /* Reset JAudio stream slot 0 state (0x80368e00 + 0x20000 + 6532) to 4 (idle/stopped). */
    wr32(0x8038a784u, 4u);
}

/* Jac_StreamStartPlay @ 0x8001d420:
 * Guard against infinite spin loop in Jac_StartDemoSound (0x8001a074) when a cutscene
 * stream is waiting for DSP stream buffer decode. */
void hle_JacStreamStartPlay(Cpu *c) {
    static u32 s_wait_polls;
    o_8001d420(c);
    if (c->r[3] == 0) {
        if (++s_wait_polls >= 8u) {
            s_wait_polls = 0;
            c->r[3] = 1;
        }
    } else {
        s_wait_polls = 0;
    }
}

/* Navi::refresh(Graphics&) @ 0x800febf8:
 * Inject dominant-hand pointer-ray offset (+1748, +1756) right before Pikmin computes
 * mCursorWorldPos (+1776, +1784) and snaps it to terrain height via MapMgr::getMinY(). */
void hle_NaviRefresh(Cpu *c) {
    u32 navi = c->r[3];
    if (g_pointer.active && valid_ptr(navi)) {
        wrf(navi + 1748u, g_pointer.gc_dx);
        wrf(navi + 1756u, g_pointer.gc_dz);
        if (g_pointer.action != 0 && g_pointer.gc_dist > 2.0f) {
            wrf(navi + 160u, g_pointer.gc_yaw);
        }
    }
    o_800febf8(c);
}

/* Navi::callPikis(float) @ 0x800fb390:
 * Ensure whistle center (+1776, +1784) is locked to the hand-ray hit point. */
void hle_NaviCallPikis(Cpu *c) {
    u32 navi = c->r[3];
    if (g_pointer.active && valid_ptr(navi)) {
        float ox = rdf(navi + 148u), oz = rdf(navi + 156u);
        wrf(navi + 1776u, ox + g_pointer.gc_dx);
        wrf(navi + 1784u, oz + g_pointer.gc_dz);
    }
    o_800fb390(c);
}

/* NaviThrowState::procAnimMsg(Navi*, MsgAnim*) @ 0x801080dc:
 * Aim Olimar's facing (+160) and exact throw distance (+2048) directly at the hand-ray target. */
void hle_NaviThrowProcAnimMsg(Cpu *c) {
    u32 navi = c->r[4];
    if (g_pointer.active && valid_ptr(navi)) {
        if (g_pointer.gc_dist > 2.0f) {
            wrf(navi + 160u, g_pointer.gc_yaw);
        }
        u32 prop = rd32(navi + 548u);
        if (valid_ptr(prop)) {
            float max_cur = rdf(prop + 344u);
            float max_thr = rdf(prop + 360u);
            float min_thr = rdf(prop + 376u);
            if (isfinite(max_cur) && isfinite(max_thr) && isfinite(min_thr) && max_thr > min_thr + 1.0f) {
                float frac = (g_pointer.gc_dist - min_thr) / (max_thr - min_thr);
                if (frac < 0.0f) frac = 0.0f;
                if (frac > 1.0f) frac = 1.0f;
                wrf(navi + 2048u, frac * max_cur);
            }
        }
    }
    o_801080dc(c);
}
