/* Luigi's Mansion AR Decorations & Haunted Room Easter Eggs:
 * - Hand-carved curved 3D Baroque picture frame using authentic game frame textures (marioe.mdl)
 * - Real 3D Boo model (telesa.mdl, 412 triangles) peeking & reacting shyly to your gaze
 * - Real game paintings (Mario's Painting + Neville Portrait Ghost) on your AR walls
 * - Spooky floor mist, floating ectoplasm motes, and 3D lightning forks
 * - Every element individually toggleable in VR settings (S_FRAME, S_BOOS, S_PORTRAITS, S_ATMOS, S_HUD) */
#include "vr.h"
#include "list.h"
#include "decor_assets.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

const unsigned char *decor_atlas_pixels(void) { return g_decor_atlas; }

static void put3t(UiVertex *v, const Pose *at, float x, float y, float z, float u, float tv, u32 c) {
    for (int i = 0; i < 3; i++)
        v->p[i] = at->p[i] + x * at->m[0][i] + y * at->m[1][i] + z * at->m[2][i];
    v->uv[0] = u; v->uv[1] = tv;
    v->c[0] = (u8)(c >> 24); v->c[1] = (u8)(c >> 16); v->c[2] = (u8)(c >> 8); v->c[3] = (u8)c;
}

static void push_tris(Blob *b, const UiVertex *v, u32 n) {
    memcpy(blob_add(b, n * (u32)sizeof(UiVertex)), v, n * sizeof(UiVertex));
}

static void quad3(Blob *b, const Pose *at,
                  float x0, float y0, float z0, float x1, float y1, float z1,
                  float x2, float y2, float z2, float x3, float y3, float z3, u32 c) {
    UiVertex v[6];
    put3t(&v[0], at, x0, y0, z0, -1.0f, 0.0f, c);
    put3t(&v[1], at, x1, y1, z1, -1.0f, 0.0f, c);
    put3t(&v[2], at, x2, y2, z2, -1.0f, 0.0f, c);
    put3t(&v[3], at, x0, y0, z0, -1.0f, 0.0f, c);
    put3t(&v[4], at, x2, y2, z2, -1.0f, 0.0f, c);
    put3t(&v[5], at, x3, y3, z3, -1.0f, 0.0f, c);
    push_tris(b, v, 6);
}

/* Textured quad mapping atlas pixel rect (ax, ay, aw, ah) onto 4 arbitrary 3D corners. */
static void quad3_tex(Blob *b, const Pose *at,
                      float x0, float y0, float z0, float x1, float y1, float z1,
                      float x2, float y2, float z2, float x3, float y3, float z3,
                      float u0, float v0, float u1, float v1, u32 c) {
    UiVertex v[6];
    put3t(&v[0], at, x0, y0, z0, u0, v1, c);
    put3t(&v[1], at, x1, y1, z1, u1, v1, c);
    put3t(&v[2], at, x2, y2, z2, u1, v0, c);
    put3t(&v[3], at, x0, y0, z0, u0, v1, c);
    put3t(&v[4], at, x2, y2, z2, u1, v0, c);
    put3t(&v[5], at, x3, y3, z3, u0, v0, c);
    push_tris(b, v, 6);
}

/* Helper: atlas pixel rect -> normalized UV with 0.5px inset to prevent bleed. */
static void atlas_uv(int ax, int ay, int aw, int ah, float *u0, float *v0, float *u1, float *v1) {
    *u0 = ((float)ax + 0.5f) / (float)DECOR_ATLAS_W;
    *v0 = ((float)ay + 0.5f) / (float)DECOR_ATLAS_H;
    *u1 = ((float)(ax + aw) - 0.5f) / (float)DECOR_ATLAS_W;
    *v1 = ((float)(ay + ah) - 0.5f) / (float)DECOR_ATLAS_H;
}

static void sprite3(Blob *b, const Pose *at, float cx, float cy, float cz, float hw, float hh,
                    int ax, int ay, int aw, int ah, int flip_x, int flip_y, u32 c) {
    float u0, v0, u1, v1;
    atlas_uv(ax, ay, aw, ah, &u0, &v0, &u1, &v1);
    if (flip_x) { float t = u0; u0 = u1; u1 = t; }
    if (flip_y) { float t = v0; v0 = v1; v1 = t; }
    quad3_tex(b, at, cx - hw, cy - hh, cz, cx + hw, cy - hh, cz,
              cx + hw, cy + hh, cz, cx - hw, cy + hh, cz, u0, v0, u1, v1, c);
}

static void disc3(Blob *b, const Pose *at, float cx, float cy, float cz,
                  float rx, float ry, int segs, u32 c_center, u32 c_edge) {
    if (segs < 6) segs = 6;
    if (segs > 24) segs = 24;
    UiVertex v[72];
    u32 n = 0;
    float step = 6.2831853f / (float)segs;
    for (int i = 0; i < segs; i++) {
        float a0 = (float)i * step, a1 = (float)(i + 1) * step;
        put3t(&v[n++], at, cx, cy, cz, -1.0f, 0.0f, c_center);
        put3t(&v[n++], at, cx + cosf(a0) * rx, cy + sinf(a0) * ry, cz, -1.0f, 0.0f, c_edge);
        put3t(&v[n++], at, cx + cosf(a1) * rx, cy + sinf(a1) * ry, cz, -1.0f, 0.0f, c_edge);
    }
    push_tris(b, v, n);
}

static void pose_yaw(Pose *p, float x, float y, float z, float yaw) {
    p->p[0] = x; p->p[1] = y; p->p[2] = z;
    float c = cosf(yaw), s = sinf(yaw);
    p->m[0][0] = c;  p->m[0][1] = 0; p->m[0][2] = -s;
    p->m[1][0] = 0;  p->m[1][1] = 1; p->m[1][2] = 0;
    p->m[2][0] = s;  p->m[2][1] = 0; p->m[2][2] = c;
}

static u32 shade_col(u32 rgba, float mul, float add_r, float add_g, float add_b) {
    float r = (float)((rgba >> 24) & 255u) * mul + add_r;
    float g = (float)((rgba >> 16) & 255u) * mul + add_g;
    float b = (float)((rgba >>  8) & 255u) * mul + add_b;
    u32 a = rgba & 255u;
    if (r < 0) r = 0; if (r > 255) r = 255;
    if (g < 0) g = 0; if (g > 255) g = 255;
    if (b < 0) b = 0; if (b > 255) b = 255;
    return ((u32)r << 24) | ((u32)g << 16) | ((u32)b << 8) | a;
}

/* Hand-carved curved 3D Baroque picture frame (NO blocky boxes, NO text title!).
 * Sweeps a smooth 6-segment curved ogee cross-section around all 4 mitered sides using the
 * authentic engraved gold-leaf molding (268,64 32x128) and crimson/gold fleur-de-lis inlay
 * (136,64 128x32) from marioe.mdl, adorned with transparent cutout baroque S-scrolls
 * (68,64 64x64) and carved gold ruby-gem medallions (0,64 64x64). */
static void draw_baroque_frame(Blob *b, const Pose *at, float hw, float hh, float flash,
                               int dock_hud, int mini) {
    float sc = mini ? 0.45f : 1.0f;
    float fw = 0.088f * sc;   /* total carved molding width */
    float fd = 0.048f * sc;   /* 3D sculptural relief depth */
    float fl_add = flash * 55.0f;

    /* 7 profile stations from inner edge (s=0) to outer edge (s=1):
     * curved S-shaped Baroque ogee molding (recessed inner velvet rabbet -> plump curved gold torus -> outer carved cove). */
    static const float prof_s[7] = { 0.00f, 0.14f, 0.30f, 0.50f, 0.72f, 0.88f, 1.00f };
    static const float prof_z[7] = { -0.25f, 0.15f, 0.62f, 1.00f, 0.82f, 0.42f, -0.15f };
    static const float prof_l[7] = { 0.55f, 0.82f, 1.00f, 1.08f, 0.94f, 0.72f, 0.45f };

    float gu0, gv0, gu1, gv1; /* engraved antique gold molding (32x128 vertical) */
    atlas_uv(268, 64, 32, 128, &gu0, &gv0, &gu1, &gv1);
    float vu0, vv0, vu1, vv1; /* crimson velvet + gold fleur-de-lis strip (128x32 horizontal) */
    atlas_uv(136, 64, 128, 32, &vu0, &vv0, &vu1, &vv1);

    /* Sweep the curved ogee profile around all 4 mitered rails */
    for (int k = 0; k < 6; k++) {
        float d0 = prof_s[k] * fw, d1 = prof_s[k + 1] * fw;
        float z0 = prof_z[k] * fd, z1 = prof_z[k + 1] * fd;
        float l = 0.5f * (prof_l[k] + prof_l[k + 1]);
        /* Inner velvet band (k==0) uses crimson/gold fleur-de-lis; outer 5 bands wrap the engraved gold leaf */
        int is_velvet = (k == 0);
        float tu0 = is_velvet ? vu0 : gu0 + (gu1 - gu0) * prof_s[k];
        float tu1 = is_velvet ? vu1 : gu0 + (gu1 - gu0) * prof_s[k + 1];
        float tv0 = is_velvet ? vv0 : gv0;
        float tv1 = is_velvet ? vv1 : gv1;
        u32 ct = shade_col(0xffeec8ffu, l * 1.04f, fl_add, fl_add * 0.9f, fl_add * 0.7f);
        u32 cb = shade_col(0xdcc296ffu, l * 0.88f, fl_add * 0.7f, fl_add * 0.7f, fl_add * 0.5f);
        u32 cs = shade_col(0xeed8aaffu, l * 0.96f, fl_add * 0.8f, fl_add * 0.8f, fl_add * 0.6f);

        /* Top rail (mitered 45 deg at corners) */
        if (is_velvet) {
            quad3_tex(b, at, -hw - d0, hh + d0, z0,  hw + d0, hh + d0, z0,
                       hw + d1, hh + d1, z1, -hw - d1, hh + d1, z1, tu0, tv0, tu1, tv1, ct);
            quad3_tex(b, at, -hw - d1, -hh - d1, z1,  hw + d1, -hh - d1, z1,
                       hw + d0, -hh - d0, z0, -hw - d0, -hh - d0, z0, tu0, tv0, tu1, tv1, cb);
            quad3_tex(b, at, -hw - d1, -hh - d1, z1, -hw - d0, -hh - d0, z0,
                      -hw - d0,  hh + d0, z0, -hw - d1,  hh + d1, z1, tu0, tv0, tu1, tv1, cs);
            quad3_tex(b, at,  hw + d0, -hh - d0, z0,  hw + d1, -hh - d1, z1,
                       hw + d1,  hh + d1, z1,  hw + d0,  hh + d0, z0, tu0, tv0, tu1, tv1, cs);
        } else {
            /* Map vertical engraved gold strip along each rail cleanly */
            UiVertex v[6];
            /* Top */
            put3t(&v[0], at, -hw - d0, hh + d0, z0, tu0, tv0, ct);
            put3t(&v[1], at,  hw + d0, hh + d0, z0, tu0, tv1, ct);
            put3t(&v[2], at,  hw + d1, hh + d1, z1, tu1, tv1, ct);
            put3t(&v[3], at, -hw - d0, hh + d0, z0, tu0, tv0, ct);
            put3t(&v[4], at,  hw + d1, hh + d1, z1, tu1, tv1, ct);
            put3t(&v[5], at, -hw - d1, hh + d1, z1, tu1, tv0, ct);
            push_tris(b, v, 6);
            /* Bottom */
            put3t(&v[0], at, -hw - d1, -hh - d1, z1, tu1, tv0, cb);
            put3t(&v[1], at,  hw + d1, -hh - d1, z1, tu1, tv1, cb);
            put3t(&v[2], at,  hw + d0, -hh - d0, z0, tu0, tv1, cb);
            put3t(&v[3], at, -hw - d1, -hh - d1, z1, tu1, tv0, cb);
            put3t(&v[4], at,  hw + d0, -hh - d0, z0, tu0, tv1, cb);
            put3t(&v[5], at, -hw - d0, -hh - d0, z0, tu0, tv0, cb);
            push_tris(b, v, 6);
            /* Left */
            put3t(&v[0], at, -hw - d1, -hh - d1, z1, tu1, tv0, cs);
            put3t(&v[1], at, -hw - d0, -hh - d0, z0, tu0, tv0, cs);
            put3t(&v[2], at, -hw - d0,  hh + d0, z0, tu0, tv1, cs);
            put3t(&v[3], at, -hw - d1, -hh - d1, z1, tu1, tv0, cs);
            put3t(&v[4], at, -hw - d0,  hh + d0, z0, tu0, tv1, cs);
            put3t(&v[5], at, -hw - d1,  hh + d1, z1, tu1, tv1, cs);
            push_tris(b, v, 6);
            /* Right */
            put3t(&v[0], at,  hw + d0, -hh - d0, z0, tu0, tv0, cs);
            put3t(&v[1], at,  hw + d1, -hh - d1, z1, tu1, tv0, cs);
            put3t(&v[2], at,  hw + d1,  hh + d1, z1, tu1, tv1, cs);
            put3t(&v[3], at,  hw + d0, -hh - d0, z0, tu0, tv0, cs);
            put3t(&v[4], at,  hw + d1,  hh + d1, z1, tu1, tv1, cs);
            put3t(&v[5], at,  hw + d0,  hh + d0, z0, tu0, tv1, cs);
            push_tris(b, v, 6);
        }
    }

    /* Sculpted Baroque gold S-scroll volutes curling along the top, bottom, and sides (NO text!) */
    u32 sc_col = shade_col(0xfff4d8ffu, 1.0f, fl_add, fl_add * 0.9f, fl_add * 0.6f);
    float sw = 0.105f * sc, sh = 0.072f * sc;
    float rz = fd * 1.08f;
    if (!mini) {
        /* Top arched crown scroll pair + center carved ruby rosette finial */
        sprite3(b, at, -sw * 0.92f, hh + fw * 1.02f, rz, sw, sh, 68, 64, 64, 64, 0, 0, sc_col);
        sprite3(b, at,  sw * 0.92f, hh + fw * 1.02f, rz, sw, sh, 68, 64, 64, 64, 1, 0, sc_col);
        /* Flanking outer top scrolls */
        sprite3(b, at, -hw * 0.68f, hh + fw * 0.72f, rz, sw * 0.78f, sh * 0.72f, 68, 64, 64, 64, 0, 0, sc_col);
        sprite3(b, at,  hw * 0.68f, hh + fw * 0.72f, rz, sw * 0.78f, sh * 0.72f, 68, 64, 64, 64, 1, 0, sc_col);
        /* Bottom apron baroque scrolls */
        sprite3(b, at, -sw * 0.85f, -hh - fw * 0.92f, rz, sw * 0.90f, sh * 0.82f, 68, 64, 64, 64, 0, 1, sc_col);
        sprite3(b, at,  sw * 0.85f, -hh - fw * 0.92f, rz, sw * 0.90f, sh * 0.82f, 68, 64, 64, 64, 1, 1, sc_col);
        /* Left & right mid-rail scrolls (rotated 90 deg via quad3_tex) */
        float su0, sv0, su1, sv1;
        atlas_uv(68, 64, 64, 64, &su0, &sv0, &su1, &sv1);
        float lx = -hw - fw * 0.92f, rx = hw + fw * 0.92f;
        quad3_tex(b, at, lx - sh * 0.75f, -sw * 0.85f, rz, lx + sh * 0.75f, -sw * 0.85f, rz,
                  lx + sh * 0.75f,  sw * 0.85f, rz, lx - sh * 0.75f,  sw * 0.85f, rz, su0, sv1, su1, sv0, sc_col);
        quad3_tex(b, at, rx - sh * 0.75f, -sw * 0.85f, rz, rx + sh * 0.75f, -sw * 0.85f, rz,
                  rx + sh * 0.75f,  sw * 0.85f, rz, rx - sh * 0.75f,  sw * 0.85f, rz, su1, sv1, su0, sv0, sc_col);
        /* Center crown ruby-gem floral medallion (pure ornament, no title) */
        sprite3(b, at, 0.0f, hh + fw * 1.18f, rz + 0.008f, 0.072f, 0.072f, 0, 64, 64, 64, 0, 0, sc_col);
        sprite3(b, at, 0.0f, -hh - fw * 1.02f, rz + 0.006f, 0.052f, 0.052f, 0, 64, 64, 64, 0, 0, sc_col);
    }

    /* 4 Carved Baroque Gold Floral Ruby-Gem Corner Medallions */
    float mr = (mini ? 0.048f : 0.078f);
    float cx[4] = { -hw - fw * 0.52f, hw + fw * 0.52f, hw + fw * 0.52f, -hw - fw * 0.52f };
    float cy[4] = { -hh - fw * 0.52f, -hh - fw * 0.52f, hh + fw * 0.52f, hh + fw * 0.52f };
    for (int i = 0; i < 4; i++) {
        sprite3(b, at, cx[i], cy[i], rz + 0.008f, mr, mr, 0, 64, 64, 64, 0, 0, sc_col);
    }

    /* Integrated HUD corner cartouches (subtle crimson-velvet & gold backing seated inside the
     * bottom-left & bottom-right inner frame corners when HUD == In Frame) */
    if (dock_hud && !mini) {
        float hz = 0.004f;
        /* Bottom-left Heart cartouche */
        sprite3(b, at, -hw + 0.145f, -hh + 0.068f, hz, 0.135f, 0.052f, 136, 64, 128, 32, 0, 0, 0x582428c8u);
        sprite3(b, at, -hw + 0.035f, -hh + 0.025f, hz + 0.004f, 0.042f, 0.032f, 68, 64, 64, 64, 0, 1, sc_col);
        /* Bottom-right Treasure / GBH cartouche */
        sprite3(b, at,  hw - 0.145f, -hh + 0.068f, hz, 0.135f, 0.052f, 136, 64, 128, 32, 1, 0, 0x582428c8u);
        sprite3(b, at,  hw - 0.035f, -hh + 0.025f, hz + 0.004f, 0.042f, 0.032f, 68, 64, 64, 64, 1, 1, sc_col);
    }
}

/* Real 3D Boo model from Luigi's Mansion (telesa.mdl, 412 triangles) with smooth directional
 * lighting, back-to-front depth sorting for glitch-free ghostly translucency, and shy gaze reaction! */
typedef struct { int idx; float z; } BooSort;
static int cmp_boo_tri(const void *a, const void *b) {
    float za = ((const BooSort *)a)->z, zb = ((const BooSort *)b)->z;
    return (za < zb) ? -1 : (za > zb) ? 1 : 0; /* farthest (most negative Z) first */
}

static void draw_game_boo(Blob *b, const Pose *at, const Pose *head, float radius, int shy, float t) {
    float bob = sinf(t * 3.1f) * radius * 0.14f;
    float sway = sinf(t * 1.9f) * 0.12f;
    /* When you look directly at this Boo, it blushes pink and turns shyly away! */
    float yaw = sway + (shy ? 0.55f : 0.0f);
    float cy = cosf(yaw), sy = sinf(yaw);
    float sc = radius * (shy ? 0.88f : 1.0f);

    /* Transform all 412 triangles into world space, sort back-to-front by viewer distance */
    BooSort order[BOO_TRI_COUNT];
    float wx[BOO_TRI_COUNT * 3], wy[BOO_TRI_COUNT * 3], wz[BOO_TRI_COUNT * 3];
    u32 vc[BOO_TRI_COUNT * 3];

    /* Soft key light from upper-left-front */
    float lx = -0.35f, ly = 0.62f, lz = 0.70f;
    for (int i = 0; i < BOO_TRI_COUNT * 3; i++) {
        const BooVert *gv = &g_boo_verts[i];
        /* Local rotate by yaw around Y */
        float px = (gv->p[0] * cy + gv->p[2] * sy) * sc;
        float py = gv->p[1] * sc + bob;
        float pz = (-gv->p[0] * sy + gv->p[2] * cy) * sc;
        float nx = gv->n[0] * cy + gv->n[2] * sy;
        float ny = gv->n[1];
        float nz = -gv->n[0] * sy + gv->n[2] * cy;

        wx[i] = at->p[0] + px * at->m[0][0] + py * at->m[1][0] + pz * at->m[2][0];
        wy[i] = at->p[1] + px * at->m[0][1] + py * at->m[1][1] + pz * at->m[2][1];
        wz[i] = at->p[2] + px * at->m[0][2] + py * at->m[1][2] + pz * at->m[2][2];

        float ndl = nx * lx + ny * ly + nz * lz;
        float lit = 0.58f + 0.42f * (ndl > 0.0f ? ndl : 0.0f);
        /* Subtle ghostly cyan-white rim glow */
        float rim = 1.0f - fabsf(nz);
        rim = rim * rim * 0.25f;
        float r = (lit + rim * 0.6f) * (shy ? 1.06f : 1.00f);
        float g = (lit + rim * 0.9f) * (shy ? 0.80f : 1.00f);
        float bl = (lit + rim * 1.1f) * (shy ? 0.86f : 1.02f);
        u32 ir = (u32)(r > 1.0f ? 255.0f : r * 255.0f);
        u32 ig = (u32)(g > 1.0f ? 255.0f : g * 255.0f);
        u32 ib = (u32)(bl > 1.0f ? 255.0f : bl * 255.0f);
        u32 ia = shy ? 205u : 238u;
        vc[i] = (ir << 24) | (ig << 16) | (ib << 8) | ia;
    }

    for (int ti = 0; ti < BOO_TRI_COUNT; ti++) {
        int i0 = ti * 3;
        float mx = (wx[i0] + wx[i0 + 1] + wx[i0 + 2]) * 0.333333f - head->p[0];
        float my = (wy[i0] + wy[i0 + 1] + wy[i0 + 2]) * 0.333333f - head->p[1];
        float mz = (wz[i0] + wz[i0 + 1] + wz[i0 + 2]) * 0.333333f - head->p[2];
        /* Project onto head forward axis (head->m[2] points backward, so -dot = depth) */
        order[ti].idx = ti;
        order[ti].z = -(mx * mx + my * my + mz * mz); /* farther = more negative -> drawn first */
    }
    qsort(order, BOO_TRI_COUNT, sizeof(BooSort), cmp_boo_tri);

    UiVertex *out = (UiVertex *)blob_add(b, (u32)(BOO_TRI_COUNT * 3) * (u32)sizeof(UiVertex));
    for (int k = 0; k < BOO_TRI_COUNT; k++) {
        int i0 = order[k].idx * 3;
        for (int j = 0; j < 3; j++) {
            int vi = i0 + j;
            UiVertex *o = &out[k * 3 + j];
            o->p[0] = wx[vi]; o->p[1] = wy[vi]; o->p[2] = wz[vi];
            o->uv[0] = g_boo_verts[vi].uv[0];
            o->uv[1] = g_boo_verts[vi].uv[1];
            u32 c = vc[vi];
            o->c[0] = (u8)(c >> 24); o->c[1] = (u8)(c >> 16); o->c[2] = (u8)(c >> 8); o->c[3] = (u8)c;
        }
    }
}

/* Spooky 3D branching lightning bolt above/behind the frame */
static void draw_lightning(Blob *b, const Pose *at, float x0, float y0, float z0, float scale, float intensity) {
    if (intensity <= 0.01f) return;
    static const float pts[7][2] = {
        { 0.00f, 0.55f }, { -0.07f, 0.36f }, { 0.05f, 0.24f }, { -0.04f, 0.10f },
        { 0.04f, -0.02f }, { -0.03f, -0.14f }, { 0.02f, -0.24f }
    };
    u32 glow = ((u32)(intensity * 135.0f)) | 0x80c8ff00u;
    u32 core = ((u32)(intensity * 245.0f)) | 0xe8f8ff00u;
    for (int i = 0; i < 6; i++) {
        float ax = x0 + pts[i][0] * scale, ay = y0 + pts[i][1] * scale;
        float bx = x0 + pts[i + 1][0] * scale, by = y0 + pts[i + 1][1] * scale;
        float dx = bx - ax, dy = by - ay;
        float len = sqrtf(dx * dx + dy * dy);
        if (len < 1e-4f) continue;
        float nx = -dy / len, ny = dx / len;
        float wg = 0.028f * scale, wc = 0.009f * scale;
        quad3(b, at, ax - nx * wg, ay - ny * wg, z0, ax + nx * wg, ay + ny * wg, z0,
              bx + nx * wg, by + ny * wg, z0, bx - nx * wg, by - ny * wg, z0, glow);
        quad3(b, at, ax - nx * wc, ay - ny * wc, z0 + 0.002f, ax + nx * wc, ay + ny * wc, z0 + 0.002f,
              bx + nx * wc, by + ny * wc, z0 + 0.002f, bx - nx * wc, by - ny * wc, z0 + 0.002f, core);
    }
}

/* Real Luigi's Mansion portrait paintings on your AR walls (Mario's Painting & Neville Portrait Ghost) */
static void draw_game_painting(Blob *b, float x, float y, float z, float yaw, int which, float flash) {
    Pose p;
    pose_yaw(&p, x, y, z, yaw);
    float hw = 0.24f, hh = 0.30f;
    int ax = (which == 0) ? 0 : 200;
    u32 c = shade_col(0xe8e4f0ffu, 1.0f, flash * 45.0f, flash * 45.0f, flash * 55.0f);
    sprite3(b, &p, 0.0f, 0.0f, -0.004f, hw, hh, ax, 256, 192, 240, 0, 0, c);
    draw_baroque_frame(b, &p, hw, hh, flash, 0, 1);
}

void decor_draw(Blob *decor, int view_mode, int stereo, int has_cam, float scale, const Pose *head, u32 frame) {
    if (!vr_passthrough()) return;
    int show_frame     = settings_value(S_FRAME);
    int show_boos      = settings_value(S_BOOS);
    int show_portraits = settings_value(S_PORTRAITS);
    int show_atmos     = settings_value(S_ATMOS);
    int hud_mode       = settings_value(S_HUD);
    if (!show_frame && !show_boos && !show_portraits && !show_atmos) return;

    float sc = scale > 0.05f ? scale : 1.0f;
    float t = (float)frame / 60.0f;

    /* Periodic atmospheric lightning flicker (every ~22 seconds, brief double-flash) */
    float flash = 0.0f;
    if (show_atmos) {
        float cyc = fmodf(t + 6.0f, 22.0f);
        if (cyc < 0.10f) flash = 1.0f - cyc * 10.0f;
        else if (cyc > 0.16f && cyc < 0.28f) flash = (1.0f - (cyc - 0.16f) / 0.12f) * 0.85f;
    }

    /* 1. Spooky floor mist (behind frame) */
    if (show_atmos) {
        for (int i = 0; i < 6; i++) {
            float fi = (float)i;
            float mx = sinf(t * (0.18f + 0.04f * fi) + fi * 1.4f) * 1.25f;
            float my = -0.82f + 0.07f * sinf(t * 0.35f + fi);
            float mz = -1.35f - 0.22f * (float)(i % 3);
            Pose mp;
            pose_yaw(&mp, mx, my, mz, 0.0f);
            u32 mc = (i & 1) ? 0x5838882eu : 0x2878602au;
            disc3(decor, &mp, 0.0f, 0.0f, 0.0f, 0.62f, 0.14f, 14, mc, (mc & 0xffffff00u));
        }
    }

    /* 2. Real Luigi's Mansion paintings on the left & right walls of your AR room */
    if (show_portraits && (view_mode == VIEW_WINDOW || view_mode == VIEW_SCREEN || view_mode == VIEW_DOLLHOUSE)) {
        draw_game_painting(decor, -1.48f, 0.10f, -1.55f,  0.50f, 0, flash); /* Mario's Painting */
        draw_game_painting(decor,  1.48f, 0.10f, -1.55f, -0.50f, 1, flash); /* Neville Portrait Ghost */
    }

    /* 3. Real 3D Game Boos (telesa.mdl) peeking from behind the frame / dollhouse! */
    if (show_boos) {
        float fx = (view_mode == VIEW_WINDOW) ? (0.85f * sc + 0.11f)
                 : (view_mode == VIEW_SCREEN) ? (0.95f + 0.11f)
                 : (0.72f * sc);
        float fz = (view_mode == VIEW_WINDOW) ? -1.62f
                 : (view_mode == VIEW_SCREEN) ? -1.87f
                 : -1.25f;
        float hfwd[3] = { -head->m[2][0], -head->m[2][1], -head->m[2][2] };
        for (int b = 0; b < 2; b++) {
            float cyc = fmodf(t + (float)b * 7.5f, 15.0f);
            float peek = 0.0f;
            if (cyc < 5.0f) peek = sinf((cyc / 5.0f) * 3.1415926f);
            if (peek > 0.05f) {
                float side = (b == 0) ? 1.0f : -1.0f;
                float bx = side * (fx - 0.06f + peek * 0.24f);
                float by = (b == 0) ? 0.22f : -0.08f;
                float bz = fz - 0.04f;
                float vx = bx - head->p[0], vy = by - head->p[1], vz = bz - head->p[2];
                float vlen = sqrtf(vx * vx + vy * vy + vz * vz);
                int shy = 0;
                if (vlen > 0.01f) {
                    float dot = (vx * hfwd[0] + vy * hfwd[1] + vz * hfwd[2]) / vlen;
                    if (dot > 0.91f) { shy = 1; bx = side * (fx - 0.06f + peek * 0.12f); }
                }
                Pose bp;
                pose_yaw(&bp, bx, by, bz, side * 0.35f);
                draw_game_boo(decor, &bp, head, 0.145f, shy, t + (float)b * 2.1f);
            }
        }
    }

    /* 4. Atmospheric lightning bolt crackling behind the top of the frame */
    if (show_atmos && flash > 0.02f) {
        float fz = (view_mode == VIEW_WINDOW) ? -1.62f : (view_mode == VIEW_SCREEN) ? -1.87f : -1.25f;
        Pose lp;
        pose_yaw(&lp, 0.0f, 0.0f, fz - 0.08f, 0.0f);
        draw_lightning(decor, &lp, 0.18f, 0.72f, 0.0f, 0.95f, flash);
    }

    /* 5. Hand-carved Baroque 3D Picture Frame around BOTH windowed modes + AR overlay cards */
    if (show_frame) {
        if (stereo && view_mode == VIEW_WINDOW) {
            Pose w;
            pose_yaw(&w, 0.0f, 0.0f, -1.60f, 0.0f);
            draw_baroque_frame(decor, &w, 0.85f * sc, 0.64f * sc, flash, hud_mode == 2, 0);
        } else if (!stereo) {
            int beside = (view_mode == VIEW_DOLLHOUSE && has_cam);
            float hw = beside ? 0.56f : 0.95f;
            float hh = 0.75f * hw;
            float cx = beside ? 0.55f : 0.0f;
            float cy = beside ? -0.02f : 0.0f;
            float cz = beside ? -1.35f : -1.85f;
            float ang = beside ? -0.28f : 0.0f;
            Pose w;
            pose_yaw(&w, cx, cy, cz, ang);
            draw_baroque_frame(decor, &w, hw, hh, flash, 0, beside);
        }
    }

    /* 6. Foreground drifting ectoplasm / firefly motes */
    if (show_atmos) {
        for (int i = 0; i < 10; i++) {
            float fi = (float)i;
            float px = sinf(t * (0.42f + 0.07f * fi) + fi * 1.9f) * 1.15f;
            float py = -0.35f + 0.85f * (0.5f + 0.5f * sinf(t * (0.31f + 0.05f * fi) + fi * 2.7f));
            float pz = -1.25f - 0.35f * cosf(t * 0.25f + fi);
            float pulse = 0.45f + 0.55f * sinf(t * 3.0f + fi * 1.7f);
            u32 alpha = (u32)(pulse * 185.0f);
            u32 mc = ((i & 1) ? 0x78ffaa00u : 0x90d8ff00u) | alpha;
            Pose mp;
            pose_yaw(&mp, px, py, pz, 0.0f);
            disc3(decor, &mp, 0.0f, 0.0f, 0.0f, 0.011f, 0.011f, 8, mc, mc & 0xffffff00u);
        }
    }
}
