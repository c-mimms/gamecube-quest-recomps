/* A finished game frame as a list of drawing commands. The game side (render.c) records it;
   the GPU side (gpu.c) draws it, as often as needed and from any head pose. */
#pragma once
#include "vr.h"

enum { C_DRAW, C_UPLOAD, C_RESET, C_COPY, C_CLEAR, C_SHOW };
enum { AT_PM = 1, AT_NRM = 2, AT_NBT = 4, AT_C0 = 8, AT_C1 = 16, AT_TM = 32, AT_TC_SHIFT = 6 }; /* then 0-4 pairs of texture coordinates */
#define LAYOUTS (5 << AT_TC_SHIFT)
#define MAXTEX 4096
#define MAXPROG 2048
#define NO_TEXTURE 0xffff

typedef struct { s16 x, y, w, h; } Rect;

/* std140 */
typedef struct {
    float proj[2][16];
    float clip[2][4];       /* per eye: left, right, bottom, top in -1..1 */
    float k[4][4], reg[4][4];
    float texsize[8][4];    /* width, height, side by side */
    float su[8][4];
    float fogc[4], fogp[4], indm[6][4], inds[4][4];
    s32 aref[4];
    s32 flags[4];           /* eyes, follows the head */
} Batch;

typedef struct {
    u16 prog, layout;
    u32 batch, vertex, index, count;
    u16 tex[8], sampler[8];
    u8 prim, cull, ztest, zfunc, zwrite, color, alpha, blend, src, dst;
    float znear, zfar;
    Rect view, scissor;
} Draw;

typedef struct {
    u8 op;
    union {
        Draw d;
        struct { u16 tex, levels; u32 w, h, at; } up;
        struct { u16 tex; u8 half; Rect r; } copy;
        struct { Rect r; float c[4], z; u8 color, alpha, zwrite; } clear;
    };
} Cmd;

typedef struct { u8 *p; u32 n, cap; } Blob;

typedef struct { int active; Pose pose; float zoom, radius, clip; } Scope;

/* In tracking space. u, v is a place in the font image, or u < 0 for a plain colour. */
typedef struct { float p[3], uv[2]; u8 c[4]; } UiVertex;
void ui_box(Blob *ui, const Pose *at, float x0, float y0, float x1, float y1, u32 c);
void ui_text(Blob *ui, const Pose *at, float x, float y, float size, const char *s, u32 c);
float ui_text_width(const char *s, float size);
void settings_draw(Blob *ui);
void hands_draw(Blob *ui);
void hands_scope(Scope *s);
void message_draw(Blob *ui, const char *lines);

typedef struct {
    Blob vtx, idx, consts, batch, px, cmd;
    int stereo, copies, shown;
    int view_mode;          /* VIEW_DOLLHOUSE, VIEW_WINDOW, VIEW_SCREEN, VIEW_VR */
    float dollhouse_scale;  /* miniature world scale multiplier in VIEW_DOLLHOUSE */
    int has_cam;            /* 1 if cam_inv holds the inverse GC world-to-camera matrix */
    float cam_inv[12];      /* 3x4 row-major inverse of GC M_view (eye space -> world space) */
    float world_focus[3];   /* stabilized stage/ball pivot point for Floating AR */
    float stage_yaw;        /* horizontal course-forward yaw so course faces away from player */
    float stage_radius;     /* playable stage bounding radius (GC meters) for auto-fit */
    int cam_stationary;     /* 1 = Stationary Stage mode, 0 = Follow Ball mode */
    int hud_world;          /* 1 = render PANEL HUD into world-locked AR display texture */
    int hud_cards;          /* 1 = split HUD into Top Scoreboard + Left Speed + Right Minimap AR windows */
    float tilt_x, tilt_y;   /* live physical stage tilt [-1, 1] (+ right/far edge down) */
    int hide_bg;            /* 1 if sky/backdrop is stripped for open Floating AR */
    float slice_h;          /* unused in SMB */
    u32 frame;
    Pose head;              /* the pose the vertices are relative to */
    Centre centre;          /* what turned the headset's poses into that one */
    float world_p[3], world_m[3][3]; /* player base pose in world space for 90Hz locomotion interpolation */
    Fov fov[2];
    float eye_x[2], vignette;
    Scope scope;            /* magnified optical scope lens, when aiming a scoped weapon */
    Blob ui;                /* triangles of UiVertex drawn over the picture */
} List;

typedef struct { char *vs, *fs; } Source;
extern Source g_source[MAXPROG];

extern int g_eye_w, g_eye_h;    /* one eye's image */
#define EFB_W 640
#define EFB_H 528
#define FLAT_SCALE 2

static inline void *blob_add(Blob *b, u32 n) {
    if (b->n + n > b->cap) { b->cap = (b->n + n) * 2 + 4096; b->p = (u8 *)realloc(b->p, b->cap); }
    b->n += n;
    return b->p + b->n - n;
}

/* Takes a finished list and returns an empty one to record into. */
List *list_submit(List *l);
void list_reset(List *l);

void gpu_init(void);
/* The picture is in FBO, first row at the top. With g_vr it is always both eyes side by side: a flat frame is shown
   on a screen floating in the room, with alpha 0 around it. */
typedef void (*ShowFn)(const List *l, unsigned fbo, int w, int h);
/* AGAIN: the list was drawn before, so its textures are already loaded. */
void gpu_draw(const List *l, const Pose *head, int again, ShowFn show);
/* Loads the list's textures without drawing it. Only for lists with no copies. */
void gpu_skip(const List *l);
