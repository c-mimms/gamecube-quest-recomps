#pragma once
#include "host.h"

/* Tracking space: metres, x right, y up, z towards the player. m[0..2] are the pose's right, up and back axes. */
typedef struct { float p[3], m[3][3]; } Pose;
typedef struct { float left, right, up, down; } Fov; /* tangents, all positive for a normal eye */
typedef struct {
    Pose head;          /* relative to the standing point the game camera represents */
    Pose hand, off;     /* the weapon hand and the other one: palm position, aiming along -z */
    float grip, off_grip, trig, off_trig;
    int drop_btn;
    Pose held, off_held;/* the weapon hand (and second pistol) after grip adjustment and steadying */
    float eye_x[2];     /* eye offset from the head centre along its x axis */
    Fov fov[2];
} VrState;

/* What the headset reports. Index 0 is the left hand, 1 the right. Poses are relative to the floor. */
enum { T_A = 1, T_B = 2, T_X = 4, T_Y = 8, T_STICK0 = 16, T_STICK1 = 32, T_MENU = 64 };
typedef struct {
    Pose head, hand[2];
    float stick[2][2], trigger[2], squeeze[2];
    u32 buttons;
    int recentre;           /* the headset wants the current head position to become the centre */
} VrInput;

/* The point in the room that stands for the player's eyes in the game, and the direction that is straight ahead. */
typedef struct { float p[3], yaw; } Centre;
void platform_input(VrInput *in, u32 field);
void platform_haptic(int hand, float strength, int ms);
extern u32 g_haptic_events;

extern int g_vr;
extern VrState g_vrs;
extern float g_vignette;    /* 0 to 1: how far the edges of the view close in */
void pose_from_text(Pose *p, const char *s); /* YAW:PITCH:ROLL:X:Y:Z in degrees and metres */
void vr_init(void);
void vr_field(void);
int vr_stereo(void);        /* true while the player is in a level */
int vr_playing(void);       /* true while the player can move */
int vr_cutscene(void);      /* true during in-engine scripted camera takeovers */

#define PLAYER_DATA 0x802b4bf0u
#define WEAPON_ENTITY 1900
static inline float rdf(u32 a) { return b2f(rd32(a)); }
static inline void wrf(u32 a, float v) { wr32(a, f2b(v)); }
static inline void rdv(u32 a, float *v) { for (u32 i = 0; i < 3; i++) v[i] = rdf(a + 4 * i); }
static inline void wrv(u32 a, const float *v) { for (u32 i = 0; i < 3; i++) wrf(a + 4 * i, v[i]); }
extern float g_base_p[3], g_base_m[3][3];   /* tracking space's origin and axes in the world */
void vr_to_world(const float *v, float *o); /* direction only */
void vr_player_base(const Cpu *now, u32 who);

/* hands.c */
enum { GRIP_ALL = 128 };
extern short g_grip[GRIP_ALL + 1][6];       /* by weapon: mm right, up, forward; degrees up, right, roll */
extern int g_steady;                        /* the other hand is holding a long gun */
int hands_weapon(void);
int hands_dual(void);
int hands_watch_laser(void);
int hands_at_watch(void);
int hands_has_scope(void);
int hands_scoping(void);
void hands_scope_zoom(float dy);
int hands_camera_viewfinder(void);
float hands_camera_zoom(void);
int hands_gadget_open(void);
void hands_gadget_toggle(void);
void hands_gadget_input(const VrInput *in);
int hands_manual_reload(void);
int hands_has_reserve(u32 data);
void hands_track(void);
void hands_barrel(int off, float *from, float *along);
void hands_select_barrel(u32 data);
void hands_recoil(int off, float amount);
void hands_step(const Cpu *now, u32 who);
int hands_throw_fire(void);
void hands_target(const Cpu *now, u32 who);

/* play.c */
extern float g_turn;        /* turn waiting to be applied to the player, radians to the right */
void play_pad(Pad *p, u32 field);
void play_recentre(void);
void play_track(void);      /* reads the headset and updates g_vrs */
Centre play_centre(void);
Pose play_tracked(const Centre *c, const Pose *raw); /* a reported pose, seen from the centre */
int play_hand(void);        /* the weapon hand's index */

/* settings.c */
enum { S_TURN, S_ANGLE, S_SPEED, S_MOVE, S_VIGNETTE, S_POSTURE, S_HEIGHT, S_HAND, S_STEADY, S_DOT, S_RELOAD, S_HUD, S_VIEW, S_COUNT };
enum { STEADY_GRIP, STEADY_NEAR, STEADY_OFF };
enum { RELOAD_MANUAL, RELOAD_BUTTON };
enum { HUD_WATCH, HUD_BOTH };
enum { DOT_OFF, DOT_AIMING, DOT_ON };
enum { VIEW_STEREO, VIEW_SCREEN };
extern int g_set[S_COUNT];
int settings_value(int s);  /* the number the chosen option stands for */
enum { PAGE_CLOSED, PAGE_MAIN, PAGE_GRIP, PAGE_CONTROLS };
extern int g_settings_open;   /* which page shows; the game keeps running behind the grip page */
void settings_load(void);
void settings_open(int page);
void settings_input(const VrInput *in);
