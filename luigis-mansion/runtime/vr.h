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

static inline float rdf(u32 a) { return b2f(rd32(a)); }
static inline void wrf(u32 a, float v) { wr32(a, f2b(v)); }

/* View modes (hot-swappable in-game; enum values match rows[S_VIEW] indices in settings.c) */
enum {
    VIEW_WINDOW    = 0,  /* Framed 3D AR portal window with head-tracked parallax */
    VIEW_DOLLHOUSE = 1,  /* Tabletop cutaway AR diorama anchored in passthrough */
    VIEW_SCREEN    = 2,  /* Floating cinema screen in passthrough */
    VIEW_VR        = 3,  /* Full-scale stereo VR inside the room */
};

/* Dollhouse anchor transform (in tracking/floor space) */
typedef struct {
    float p[3];          /* centre of the dollhouse table/stage (metres) */
    float yaw;           /* rotation around Y (radians) */
    float scale;         /* dollhouse scale multiplier (default ~0.55m wide) */
    int grabbing;        /* 1 if user is moving/rotating/scaling the anchor */
    int grab_hand;       /* which hand holds the anchor */
    float grab_off[3];
    float grab_yaw_base;
    float grab_hand_yaw;
} DollhouseAnchor;
extern DollhouseAnchor g_dollhouse;
void dollhouse_update(const VrInput *in);
void dollhouse_recentre(const Pose *head);

/* Settings panel */
enum { S_VIEW, S_SCALE, S_SLICE, S_HUD, S_FRAME, S_BOOS, S_PORTRAITS, S_ATMOS, S_MOTION_AIM, S_TURN, S_PASSTHROUGH, S_HEIGHT, S_HAND, S_COUNT };
extern int g_set[S_COUNT];
int settings_value(int s);
enum { PAGE_CLOSED, PAGE_MAIN, PAGE_CONTROLS };
extern int g_settings_open;
void settings_load(void);
void settings_open(int page);
void settings_input(const VrInput *in);

/* Stubs shared with Nightfire's render/gpu layer */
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
