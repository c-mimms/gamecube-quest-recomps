/* Mac test harness: draws each finished frame at once and shows it in a window or saves it.
   NF_REDRAW=YAW:PITCH:ROLL:X:Y:Z draws every frame a second time from that head pose, as a headset would between game frames. */
#include "../runtime/render.h"
#include "../runtime/list.h"
#include "../runtime/gl.h"
#include <SDL3/SDL.h>
#include <math.h>
#include <unistd.h>

/* Simulated headset. NF_HEAD=YAW:PITCH:ROLL:X:Y:Z and NF_HAND, NF_OFFHAND likewise; the hands move from their rest place.
   NF_TOUCH=FIELD:HOLD:CONTROL=VALUE,... with CONTROL one of lx ly rx ry lt rt lg rg a b x y l3 r3 menu, or yaw for the head. */
void platform_input(VrInput *in, u32 field) {
    memset(in, 0, sizeof *in);
    float yaw = 0, ox = 0, oy = 0, oz = 0, wx = 0, wy = 0, wz = 0, hp = 0, hr = 0;
    struct { const char *name; float *v; u32 bit; } c[] = {
        { "lx", &in->stick[0][0], 0 }, { "ly", &in->stick[0][1], 0 }, { "rx", &in->stick[1][0], 0 }, { "ry", &in->stick[1][1], 0 },
        { "lt", &in->trigger[0], 0 }, { "rt", &in->trigger[1], 0 }, { "lg", &in->squeeze[0], 0 }, { "rg", &in->squeeze[1], 0 }, { "yaw", &yaw, 0 },
        { "ox", &ox, 0 }, { "oy", &oy, 0 }, { "oz", &oz, 0 }, { "wx", &wx, 0 }, { "wy", &wy, 0 }, { "wz", &wz, 0 },
        { "hp", &hp, 0 }, { "hr", &hr, 0 },
        { "a", 0, T_A }, { "b", 0, T_B }, { "x", 0, T_X }, { "y", 0, T_Y }, { "l3", 0, T_STICK0 }, { "r3", 0, T_STICK1 }, { "menu", 0, T_MENU } };
    for (const char *s = getenv("NF_TOUCH"); s && *s; s = strchr(s, ',') ? strchr(s, ',') + 1 : 0) {
        unsigned at, hold; char name[8]; float v;
        if (sscanf(s, "%u:%u:%7[a-z0-9]=%f", &at, &hold, name, &v) != 4 || field < at || field >= at + hold) continue;
        for (u32 i = 0; i < sizeof c / sizeof c[0]; i++) if (!strcmp(c[i].name, name)) { if (c[i].v) *c[i].v = v; else in->buttons |= c[i].bit; }
    }
    char text[128]; const char *h = getenv("NF_HEAD");
    pose_from_text(&in->head, h);
    if (yaw != 0) { snprintf(text, sizeof text, "%f", yaw); pose_from_text(&in->head, text); }
    pose_from_text(&in->hand[1], getenv("NF_HAND")); pose_from_text(&in->hand[0], getenv("NF_OFFHAND"));
    if (hp != 0 || hr != 0) { snprintf(text, sizeof text, "0:%f:%f", hp, hr); pose_from_text(&in->hand[1], text); }
    for (int i = 0; i < 2; i++) { in->hand[i].p[0] += i ? 0.265f : -0.265f; in->hand[i].p[1] -= 0.25f; in->hand[i].p[2] -= 0.60f; }
    in->hand[0].p[0] += ox; in->hand[0].p[1] += oy; in->hand[0].p[2] += oz;
    in->hand[1].p[0] += wx; in->hand[1].p[1] += wy; in->hand[1].p[2] += wz;
}

void platform_haptic(int hand, float strength, int ms) {
    (void)hand;
    if (strength > 0.01f && ms > 0) g_haptic_events++;
}

static SDL_Window *window;
static SDL_AudioStream *audio_stream;
static int shown, stereo, shot_every = -1, fast_headless;
static u32 cur_field;
static GLuint out_fbo[2]; /* flat, stereo */
static Pose redraw; static int redraws;

static void SDLCALL audio_cb(void *user, SDL_AudioStream *s, int additional, int total) {
    (void)user; (void)total;
    s16 buf[1024];
    while (additional > 0) {
        u32 n = (u32)(additional / 4);
        if (n > 512) n = 512;
        if (!n) break;
        audio_pull(buf, n);
        SDL_PutAudioStreamData(s, buf, (int)(n * 4));
        additional -= (int)(n * 4);
    }
}

static void size(int s, int *w, int *h) { *w = s ? 2 * g_eye_w : EFB_W * FLAT_SCALE; *h = s ? g_eye_h : 480 * FLAT_SCALE; }

static void keep(const List *l, unsigned fbo, int w, int h) {
    stereo = g_vr;
    glBindFramebuffer(GL_READ_FRAMEBUFFER, fbo); glBindFramebuffer(GL_DRAW_FRAMEBUFFER, out_fbo[stereo]);
    glBlitFramebuffer(0, 0, w, h, 0, 0, w, h, GL_COLOR_BUFFER_BIT, GL_NEAREST);
}

List *list_submit(List *l) {
    int draw = !fast_headless || shown || !shot_every || (cur_field + 4) % (u32)shot_every < 5;
    gpu_draw(l, g_vr ? &g_vrs.head : &l->head, 0, draw ? keep : 0);
    if (draw && redraws) gpu_draw(l, &redraw, 1, keep);
    list_reset(l);
    return l;
}

static void save_shot(u32 frame) {
    char name[256]; snprintf(name, sizeof name, "%s/f%06u.ppm", getenv("NF_SHOT_DIR") ? getenv("NF_SHOT_DIR") : "build/shots", frame);
    int w, h; size(stereo, &w, &h);
    u8 *rgba = malloc((size_t)(w * h * 4));
    u8 *rgb = malloc((size_t)(w * h * 3));
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, out_fbo[stereo]);
    glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    int checker = getenv("SMB_CHECKER") != 0 || getenv("LM_CHECKER") != 0;
    u64 trans = 0, opaq = 0;
    int ew = stereo ? w / 2 : w;
    int x0 = ew, x1 = -1, y0 = h, y1 = -1;
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            size_t si = (size_t)(y * w + x) * 4, di = (size_t)(y * w + x) * 3;
            u8 r = rgba[si], g = rgba[si + 1], b = rgba[si + 2], a = rgba[si + 3];
            if (x < ew) {
                if (a < 8) trans++;
                else {
                    opaq++;
                    if (x < x0) x0 = x;
                    if (x > x1) x1 = x;
                    if (y < y0) y0 = y;
                    if (y > y1) y1 = y;
                }
            }
            if (checker && a < 255) {
                u8 bg = (((x >> 4) ^ (y >> 4)) & 1) ? 70 : 110;
                r = (u8)((r * a + bg * (255 - a)) / 255);
                g = (u8)((g * a + bg * (255 - a)) / 255);
                b = (u8)((b * a + bg * (255 - a)) / 255);
            }
            rgb[di] = r; rgb[di + 1] = g; rgb[di + 2] = b;
        }
    }
    if (stereo) {
        printf("[shot f%06u eye0 %dx%d] passthrough=%.1f%% opaque=%.1f%% bbox=[%d..%d, %d..%d]\n",
               frame, ew, h, 100.0 * (double)trans / (double)(ew * h), 100.0 * (double)opaq / (double)(ew * h), x0, x1, y0, y1);
    }
    FILE *f = fopen(name, "wb");
    if (f) { fprintf(f, "P6 %d %d 255\n", w, h); fwrite(rgb, 1, (size_t)(w * h * 3), f); fclose(f); }
    free(rgba); free(rgb);
}

void platform_field(u32 frame) {
    cur_field = frame;
    if (shot_every < 0) { shot_every = getenv("NF_SHOT_EVERY") ? atoi(getenv("NF_SHOT_EVERY")) : 0; fast_headless = getenv("NF_FAST_HEADLESS") != 0; }
    if (shot_every && frame % (u32)shot_every == 0) save_shot(frame);
    if (!shown) return;
    SDL_Event e; while (SDL_PollEvent(&e)) if (e.type == SDL_EVENT_QUIT) exit(0);
    int w, h, sw, sh; SDL_GetWindowSizeInPixels(window, &w, &h); size(stereo, &sw, &sh);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0); glBindFramebuffer(GL_READ_FRAMEBUFFER, out_fbo[stereo]);
    glBlitFramebuffer(0, sh, sw, 0, 0, 0, w, h, GL_COLOR_BUFFER_BIT, GL_LINEAR);
    SDL_GL_SwapWindow(window);
}

void platform_init(void) {
    atexit(audio_close);
    shown = getenv("NF_WINDOW") != 0;
    int want_audio = shown || getenv("NF_AUDIO") != 0;
    if (!SDL_Init(SDL_INIT_VIDEO | (want_audio ? SDL_INIT_AUDIO : 0))) { fprintf(stderr, "SDL: %s\n", SDL_GetError()); exit(6); }
    if (want_audio) {
        SDL_AudioSpec spec = { SDL_AUDIO_S16, 2, 32000 };
        audio_stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, audio_cb, 0);
        if (audio_stream) SDL_ResumeAudioStreamDevice(audio_stream);
    }
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 4); SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 1);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
    window = SDL_CreateWindow("Super Monkey Ball AR", 960, 720, SDL_WINDOW_OPENGL | SDL_WINDOW_RESIZABLE | (shown ? 0 : SDL_WINDOW_HIDDEN));
    if (!window || !SDL_GL_CreateContext(window)) { fprintf(stderr, "SDL: %s\n", SDL_GetError()); exit(6); }
    SDL_GL_SetSwapInterval(shown ? 1 : 0);
    if ((redraws = getenv("NF_REDRAW") != 0)) pose_from_text(&redraw, getenv("NF_REDRAW"));
    gpu_init();
    glGenFramebuffers(2, out_fbo);
    for (int s = 0; s < 2; s++) {
        GLuint t; int w, h; size(s, &w, &h);
        glGenTextures(1, &t); glBindTexture(GL_TEXTURE_2D, t);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, 0);
        glBindFramebuffer(GL_FRAMEBUFFER, out_fbo[s]);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t, 0);
        glClearColor(0, 0, 0, 1); glClear(GL_COLOR_BUFFER_BIT);
    }
}

static char **args;
void platform_restart(void) {
    setenv("NF_HANDOFF", "1", 1);
    execv(args[0], args);
    perror("execv"); exit(1);
}

int main(int argc, char **argv) {
    args = argv;
    return game_run(argc > 1 ? argv[1] : "disc");
}
