#pragma once
#include "host.h"

/* Tracking space: metres, x right, y up, z towards the player. m[0..2] are the pose's right, up and back axes. */
typedef struct { float p[3], m[3][3]; } Pose;
typedef struct { float left, right, up, down; } Fov; /* tangents, all positive for a normal eye */
typedef struct {
    Pose head;
    Pose hand, off;
    float grip, off_grip, trig, off_trig;
    int drop_btn;
    Pose held, off_held;
    float eye_x[2];
    Fov fov[2];
} VrState;

enum { T_A = 1, T_B = 2, T_X = 4, T_Y = 8, T_STICK0 = 16, T_STICK1 = 32, T_MENU = 64 };
typedef struct {
    Pose head, hand[2];
    float stick[2][2], trigger[2], squeeze[2];
    u32 buttons;
    int recentre;
} VrInput;

typedef struct { float p[3], yaw; } Centre;
void platform_input(VrInput *in, u32 field);
void platform_haptic(int hand, float strength, int ms);
extern u32 g_haptic_events;

extern int g_vr;
extern VrState g_vrs;
extern float g_vignette;
void pose_from_text(Pose *p, const char *s);
void vr_init(void);
void vr_field(void);
int vr_stereo(void);
int vr_playing(void);
int vr_cutscene(void);
int vr_passthrough(void);

/* Super Monkey Ball state hooks (runtime/game.c) */
int smb_game_mode(void);
int smb_game_submode(void);
int smb_curr_stage(void);
int smb_in_game(void);
int smb_in_active_play(void);
int smb_ball_pos(float out[3]);
int smb_cam_yaw(float *yaw_out);
int smb_cam_view_mtx(float out[12]);
int smb_stage_info(float center[3], float *radius, float *start_yaw);

static inline float rdf(u32 a) { return b2f(rd32(a)); }
static inline void wrf(u32 a, float v) { wr32(a, f2b(v)); }

/* View modes (hot-swappable in-game; enum values match rows[S_VIEW] indices in settings.c) */
enum {
    VIEW_DOLLHOUSE = 0,  /* Floating AR tabletop stage in passthrough (default for Super Monkey Ball!) */
    VIEW_WINDOW    = 1,  /* Framed 3D AR portal window with head-tracked parallax */
    VIEW_SCREEN    = 2,  /* Floating cinema screen in passthrough */
    VIEW_VR        = 3,  /* Full-scale stereo VR inside the sky world */
};

/* Floating stage anchor & physical hand-tilt state (in tracking space) */
typedef struct {
    float p[3];          /* anchor eye-origin in tracking space (metres) */
    float yaw;           /* anchor facing yaw around Y (radians) */
    float scale;         /* floating stage scale multiplier (default 1.0 = tabletop) */
    int grabbing;        /* 1 if user is moving/rotating/scaling the floating stage */
    int grab_hand;       /* which hand holds the anchor (single-hand move) */
    float grab_off[3];
    float grab_yaw_base;
    float grab_hand_yaw;
    /* Physical hand-grab stage tilting */
    int tilting;         /* 0=none, 1=single-hand wrist tilt, 2=two-hand tray tilt */
    int tilt_hand;       /* active hand index for single-hand tilt */
    float tilt_up0[2][3];/* hand-local vector that pointed anchor-up at grab start */
    float tray_dy0;      /* initial left.y - right.y for two-hand tray roll */
    float tilt_raw_x;    /* raw hand tilt [-1, 1] fed to GameCube left stick X */
    float tilt_raw_y;    /* raw hand tilt [-1, 1] fed to GameCube left stick Y */
    float tilt_x;        /* smoothed visual stage roll [-1, 1] (+ right edge down) */
    float tilt_y;        /* smoothed visual stage pitch [-1, 1] (+ far edge down) */
    float stage_yaw;     /* locked course-forward yaw for current floor (radians) */
    int has_stage_yaw;
} DollhouseAnchor;
extern DollhouseAnchor g_dollhouse;
void dollhouse_update(const VrInput *in);
void dollhouse_recentre(const Pose *head);

/* Pikmin AR hand-ray pointer aiming (dominant hand -> tabletop terrarium intersection) */
typedef struct {
    int active;          /* 1 when dominant hand ray hits the floating terrarium */
    int action;          /* 0=aiming, 1=throwing (A), 2=whistling (B) */
    float origin[3];     /* dominant hand ray start in anchor-relative tracking space */
    float hit[3];        /* clamped laser target point on terrarium floor (tracking space) */
    float gc_dx, gc_dz;  /* relative cursor offset from Olimar in GC world units */
    float gc_dist;       /* clamped distance from Olimar in GC world units */
    float gc_yaw;        /* facing angle atan2(gc_dx, gc_dz) in GC world radians */
    float world_focus[3];/* live tabletop world focus published by render.c */
    int has_focus;
} PikminPointer;
extern PikminPointer g_pointer;

/* Settings panel */
enum { S_VIEW, S_CAM, S_HUD, S_TILT, S_SENS, S_SCALE, S_BG, S_PASSTHROUGH, S_HAND, S_COUNT };
extern int g_set[S_COUNT];
int settings_value(int s);
enum { PAGE_CLOSED, PAGE_MAIN, PAGE_CONTROLS };
extern int g_settings_open;
void settings_load(void);
void settings_open(int page);
void settings_input(const VrInput *in);

/* Shared stubs with render/gpu layer */
extern int g_steady;
extern short g_grip[129][6];
int hands_weapon(void);
int hands_dual(void);
int hands_watch_laser(void);
int hands_at_watch(void);
int hands_has_scope(void);
int hands_scoping(void);
int hands_camera_viewfinder(void);
float hands_camera_zoom(void);
int hands_gadget_open(void);
int hands_manual_reload(void);
int hands_has_reserve(u32 data);
void hands_barrel(int off, float *from, float *along);
void hands_track(void);

extern float g_turn;
extern float g_base_p[3], g_base_m[3][3];
void play_pad(Pad *p, u32 field);
void play_recentre(void);
void play_track(void);
Centre play_centre(void);
Pose play_tracked(const Centre *c, const Pose *raw);
int play_hand(void);
