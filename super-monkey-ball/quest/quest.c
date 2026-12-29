/* The Quest app. The main thread owns the headset and the graphics chip and redraws the newest finished game frame from
   the newest head pose at the headset's own rate. The game runs on a second thread at its own 59.94 fields a second. */
#include "../runtime/render.h"
#include "../runtime/list.h"
#include "../runtime/gl.h"
#include <EGL/egl.h>
#include <aaudio/AAudio.h>
#include <android_native_app_glue.h>
#include <jni.h>
#define XR_USE_PLATFORM_ANDROID
#define XR_USE_GRAPHICS_API_OPENGL_ES
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>
#include <math.h>
#include <pthread.h>
#include <time.h>
#include <unistd.h>
#include <sys/stat.h>

static struct android_app *app;
static XrInstance instance;
static XrSystemId system_id;
static XrSession session;
static XrSpace floor_space;
static XrSwapchain chain;
static XrSwapchainImageOpenGLESKHR *images;
static GLuint chain_fbo;
static EGLDisplay display; static EGLConfig config; static EGLContext context;
static XrPassthroughLayerFB passthrough_layer;
static int running, has_passthrough, has_rate, has_levels, has_threads;
static char save_dir[400], disc_dir[440], handoff[440];
static AAudioStream *audio_stream;
static int audio_rate = 32000;

static double seconds(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (double)t.tv_sec + (double)t.tv_nsec / 1e9; }

/* Android restarts an app that quits while it is in front, unless its activity has finished. */
static void leave(void) {
    if (audio_stream) { AAudioStream_requestStop(audio_stream); AAudioStream_close(audio_stream); audio_stream = 0; }
    fflush(stdout);
    ANativeActivity_finish(app->activity);
    usleep(500000);
    _exit(0);
}

static XrResult check(XrResult r, const char *what) {
    if (XR_FAILED(r)) {
        char name[XR_MAX_RESULT_STRING_SIZE] = "";
        if (instance) xrResultToString(instance, r, name);
        fprintf(stderr, "%s failed: %d %s\n", what, r, name);
        exit(7);
    }
    return r;
}
#define XR(call) check(call, #call)
#define FUNCTION(name) PFN_##name name = 0; xrGetInstanceProcAddr(instance, #name, (PFN_xrVoidFunction *)&name)

/* ---- shared between the two threads, under LOCK ---- */
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t changed = PTHREAD_COND_INITIALIZER;
static List pool[4], *spare[4], *pending[4];
static int spares, pendings, focused, restart;
static VrInput latest;
static struct { float strength; int ms; } haptic_req[2];
/* g_haptic_events is defined in runtime/vr.c */
static Fov view_fov[2];
static float view_x[2];

List *list_submit(List *l) {
    pthread_mutex_lock(&lock);
    pending[pendings++] = l;
    while (pendings > 1 || !spares) pthread_cond_wait(&changed, &lock);
    l = spare[--spares];
    pthread_mutex_unlock(&lock);
    return l;
}

void platform_input(VrInput *in, u32 field) {
    pthread_mutex_lock(&lock);
    *in = latest;
    latest.recentre = 0;
    pthread_mutex_unlock(&lock);
}

void platform_haptic(int hand, float strength, int ms) {
    if (hand < 0 || hand > 1 || strength <= 0.01f || ms <= 0) return;
    if (strength > 1.0f) strength = 1.0f;
    pthread_mutex_lock(&lock);
    if (strength >= haptic_req[hand].strength) { haptic_req[hand].strength = strength; haptic_req[hand].ms = ms; }
    g_haptic_events++;
    pthread_mutex_unlock(&lock);
}

/* Keeps the game at its own speed and holds it while the player is in the headset's menu or has taken it off. */
void platform_field(u32 frame) {
    static double next;
    pthread_mutex_lock(&lock);
    while (!focused) pthread_cond_wait(&changed, &lock);
    pthread_mutex_unlock(&lock);
    double now = seconds();
    if (now - next > 0.1) next = now;
    next += 1001.0 / 60000;
    if (next > now) usleep((useconds_t)((next - now) * 1e6));
}

static aaudio_data_callback_result_t audio_cb(AAudioStream *s, void *user, void *data, int32_t frames) {
    (void)s; (void)user;
    if (!focused || frames <= 0) { memset(data, 0, (size_t)frames * 4); return AAUDIO_CALLBACK_RESULT_CONTINUE; }
    if (audio_rate == 32000) {
        audio_pull((s16 *)data, (u32)frames);
        return AAUDIO_CALLBACK_RESULT_CONTINUE;
    }
    /* Linear resample from 32 kHz AX output if device forces another rate (e.g. 48 kHz). */
    static s16 prev[2], cur[2];
    static u32 phase;
    u32 step = (u32)(((u64)32000 << 16) / (u32)audio_rate);
    s16 *out = (s16 *)data;
    for (int32_t i = 0; i < frames; i++) {
        while (phase >= 65536u) {
            prev[0] = cur[0]; prev[1] = cur[1];
            audio_pull(cur, 1);
            phase -= 65536u;
        }
        out[2 * i]     = (s16)(prev[0] + (((s32)(cur[0] - prev[0]) * (s32)phase) >> 16));
        out[2 * i + 1] = (s16)(prev[1] + (((s32)(cur[1] - prev[1]) * (s32)phase) >> 16));
        phase += step;
    }
    return AAUDIO_CALLBACK_RESULT_CONTINUE;
}

static void audio_init(void) {
    AAudioStreamBuilder *b = 0;
    if (AAudio_createStreamBuilder(&b) != AAUDIO_OK || !b) return;
    AAudioStreamBuilder_setDirection(b, AAUDIO_DIRECTION_OUTPUT);
    AAudioStreamBuilder_setSampleRate(b, 32000);
    AAudioStreamBuilder_setChannelCount(b, 2);
    AAudioStreamBuilder_setFormat(b, AAUDIO_FORMAT_PCM_I16);
    AAudioStreamBuilder_setSharingMode(b, AAUDIO_SHARING_MODE_SHARED);
    AAudioStreamBuilder_setPerformanceMode(b, AAUDIO_PERFORMANCE_MODE_LOW_LATENCY);
    AAudioStreamBuilder_setUsage(b, AAUDIO_USAGE_GAME);
    AAudioStreamBuilder_setDataCallback(b, audio_cb, 0);
    if (AAudioStreamBuilder_openStream(b, &audio_stream) == AAUDIO_OK && audio_stream) {
        audio_rate = AAudioStream_getSampleRate(audio_stream);
        if (audio_rate <= 0) audio_rate = 32000;
        AAudioStream_requestStart(audio_stream);
        printf("audio: AAudio %d Hz, %d ch\n", audio_rate, AAudioStream_getChannelCount(audio_stream));
    } else printf("audio: AAudio open failed\n");
    AAudioStreamBuilder_delete(b);
}

void platform_init(void) {
    unlink(handoff);
    pthread_mutex_lock(&lock);
    memcpy(g_vrs.fov, view_fov, sizeof view_fov); memcpy(g_vrs.eye_x, view_x, sizeof view_x);
    pthread_mutex_unlock(&lock);
}

/* The game may call this on a stack that Java does not know, so the main thread does the work. */
void platform_restart(void) {
    pthread_mutex_lock(&lock);
    restart = 1;
    pthread_mutex_unlock(&lock);
    for (;;) sleep(1000);
}

static void *game_thread(void *unused) {
    (void)unused;
    if (has_threads && session) {
        FUNCTION(xrSetAndroidApplicationThreadKHR);
        xrSetAndroidApplicationThreadKHR(session, XR_ANDROID_THREAD_TYPE_APPLICATION_MAIN_KHR, (u32)gettid());
    }
    game_run(disc_dir);
    exit(0);
}

static void start_game(void) {
    setenv("SMB_VR", "1", 0);
    setenv("NF_VR", "1", 0);
    pthread_t t; pthread_attr_t a;
    pthread_attr_init(&a); pthread_attr_setstacksize(&a, 64u << 20);
    if (pthread_create(&t, &a, game_thread, 0)) { fprintf(stderr, "no game thread\n"); exit(7); }
}

static void relaunch(void) {
    JNIEnv *e; JavaVM *vm = app->activity->vm; jobject me = app->activity->clazz;
    (*vm)->AttachCurrentThread(vm, &e, 0);
    jclass activity = (*e)->GetObjectClass(e, me);
    jobject packages = (*e)->CallObjectMethod(e, me, (*e)->GetMethodID(e, activity, "getPackageManager", "()Landroid/content/pm/PackageManager;"));
    jobject name = (*e)->CallObjectMethod(e, me, (*e)->GetMethodID(e, activity, "getPackageName", "()Ljava/lang/String;"));
    jobject intent = (*e)->CallObjectMethod(e, packages, (*e)->GetMethodID(e, (*e)->GetObjectClass(e, packages), "getLaunchIntentForPackage", "(Ljava/lang/String;)Landroid/content/Intent;"), name);
    if (intent) {
        (*e)->CallObjectMethod(e, intent, (*e)->GetMethodID(e, (*e)->GetObjectClass(e, intent), "addFlags", "(I)Landroid/content/Intent;"), 0x10008000);
        (*e)->CallVoidMethod(e, me, (*e)->GetMethodID(e, activity, "startActivity", "(Landroid/content/Intent;)V"), intent);
    }
    if ((*e)->ExceptionCheck(e)) (*e)->ExceptionDescribe(e);
    fflush(stdout);
    _exit(0);
}

/* ---- controllers ---- */
enum { ACT_POSE, ACT_GRIP, ACT_STICK, ACT_TRIGGER, ACT_SQUEEZE, ACT_LOW, ACT_HIGH, ACT_CLICK, ACT_MENU, ACT_HAPTIC, ACTS };
static XrAction act[ACTS];
static XrActionSet acts;
static XrPath hand_path[2];
static XrSpace aim_space[2], grip_space[2];

static XrPath path(const char *s) { XrPath p; XR(xrStringToPath(instance, s, &p)); return p; }

static void actions_init(void) {
    static const struct { const char *name; XrActionType type; const char *at[2]; } def[ACTS] = {
        { "aim", XR_ACTION_TYPE_POSE_INPUT, { "aim/pose", "aim/pose" } },
        { "grip", XR_ACTION_TYPE_POSE_INPUT, { "grip/pose", "grip/pose" } },
        { "stick", XR_ACTION_TYPE_VECTOR2F_INPUT, { "thumbstick", "thumbstick" } },
        { "trigger", XR_ACTION_TYPE_FLOAT_INPUT, { "trigger/value", "trigger/value" } },
        { "squeeze", XR_ACTION_TYPE_FLOAT_INPUT, { "squeeze/value", "squeeze/value" } },
        { "lower_button", XR_ACTION_TYPE_BOOLEAN_INPUT, { "x/click", "a/click" } },
        { "upper_button", XR_ACTION_TYPE_BOOLEAN_INPUT, { "y/click", "b/click" } },
        { "stick_press", XR_ACTION_TYPE_BOOLEAN_INPUT, { "thumbstick/click", "thumbstick/click" } },
        { "menu", XR_ACTION_TYPE_BOOLEAN_INPUT, { "menu/click", 0 } },
        { "haptic", XR_ACTION_TYPE_VIBRATION_OUTPUT, { "haptic", "haptic" } } };
    static const char *side[2] = { "left", "right" };
    XrActionSetCreateInfo set = { XR_TYPE_ACTION_SET_CREATE_INFO, .actionSetName = "game", .localizedActionSetName = "Game" };
    XR(xrCreateActionSet(instance, &set, &acts));
    hand_path[0] = path("/user/hand/left"); hand_path[1] = path("/user/hand/right");
    XrActionSuggestedBinding bind[2 * ACTS]; u32 n = 0;
    for (int a = 0; a < ACTS; a++) {
        XrActionCreateInfo i = { XR_TYPE_ACTION_CREATE_INFO, .actionType = def[a].type, .countSubactionPaths = 2, .subactionPaths = hand_path };
        strcpy(i.actionName, def[a].name); strcpy(i.localizedActionName, def[a].name);
        XR(xrCreateAction(acts, &i, &act[a]));
        const char *dir = def[a].type == XR_ACTION_TYPE_VIBRATION_OUTPUT ? "output" : "input";
        for (int h = 0; h < 2; h++) if (def[a].at[h]) {
            char p[100]; snprintf(p, sizeof p, "/user/hand/%s/%s/%s", side[h], dir, def[a].at[h]);
            bind[n++] = (XrActionSuggestedBinding){ act[a], path(p) };
        }
    }
    XrInteractionProfileSuggestedBinding s = { XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING, .interactionProfile = path("/interaction_profiles/oculus/touch_controller"), .countSuggestedBindings = n, .suggestedBindings = bind };
    XR(xrSuggestInteractionProfileBindings(instance, &s));
    XrSessionActionSetsAttachInfo at = { XR_TYPE_SESSION_ACTION_SETS_ATTACH_INFO, .countActionSets = 1, .actionSets = &acts };
    XR(xrAttachSessionActionSets(session, &at));
    for (int h = 0; h < 2; h++) {
        XrActionSpaceCreateInfo i = { XR_TYPE_ACTION_SPACE_CREATE_INFO, .action = act[ACT_POSE], .subactionPath = hand_path[h], .poseInActionSpace = { .orientation = { 0, 0, 0, 1 } } };
        XR(xrCreateActionSpace(session, &i, &aim_space[h]));
        i.action = act[ACT_GRIP];
        XR(xrCreateActionSpace(session, &i, &grip_space[h]));
    }
}

static Pose from_xr(const XrPosef *x) {
    XrQuaternionf q = x->orientation;
    return (Pose){ { x->position.x, x->position.y, x->position.z }, {
        { 1 - 2 * (q.y * q.y + q.z * q.z), 2 * (q.x * q.y + q.w * q.z), 2 * (q.x * q.z - q.w * q.y) },
        { 2 * (q.x * q.y - q.w * q.z), 1 - 2 * (q.x * q.x + q.z * q.z), 2 * (q.y * q.z + q.w * q.x) },
        { 2 * (q.x * q.z + q.w * q.y), 2 * (q.y * q.z - q.w * q.x), 1 - 2 * (q.x * q.x + q.y * q.y) } } };
}

#define TRACKED (XR_SPACE_LOCATION_POSITION_VALID_BIT | XR_SPACE_LOCATION_ORIENTATION_VALID_BIT)

static void read_controllers(VrInput *in, XrTime when) {
    XrActiveActionSet active = { acts, XR_NULL_PATH };
    XrActionsSyncInfo sync = { XR_TYPE_ACTIONS_SYNC_INFO, .countActiveActionSets = 1, .activeActionSets = &active };
    in->buttons = 0;
    if (xrSyncActions(session, &sync) != XR_SUCCESS) { memset(in->stick, 0, sizeof in->stick); memset(in->trigger, 0, sizeof in->trigger); memset(in->squeeze, 0, sizeof in->squeeze); return; }
    static const u32 bit[3][2] = { { T_X, T_A }, { T_Y, T_B }, { T_STICK0, T_STICK1 } };
    for (int h = 0; h < 2; h++) {
        XrActionStateGetInfo g = { XR_TYPE_ACTION_STATE_GET_INFO, .subactionPath = hand_path[h] };
        XrActionStateVector2f v = { XR_TYPE_ACTION_STATE_VECTOR2F };
        XrActionStateFloat f = { XR_TYPE_ACTION_STATE_FLOAT };
        XrActionStateBoolean b = { XR_TYPE_ACTION_STATE_BOOLEAN };
        g.action = act[ACT_STICK]; xrGetActionStateVector2f(session, &g, &v);
        in->stick[h][0] = v.currentState.x; in->stick[h][1] = v.currentState.y;
        g.action = act[ACT_TRIGGER]; xrGetActionStateFloat(session, &g, &f); in->trigger[h] = f.currentState;
        g.action = act[ACT_SQUEEZE]; xrGetActionStateFloat(session, &g, &f); in->squeeze[h] = f.currentState;
        for (int k = 0; k < 3; k++) { g.action = act[ACT_LOW + k]; xrGetActionStateBoolean(session, &g, &b); if (b.isActive && b.currentState) in->buttons |= bit[k][h]; }
        if (!h) { g.action = act[ACT_MENU]; xrGetActionStateBoolean(session, &g, &b); if (b.isActive && b.currentState) in->buttons |= T_MENU; }
        XrSpaceLocation aim = { XR_TYPE_SPACE_LOCATION }, grip = { XR_TYPE_SPACE_LOCATION };
        xrLocateSpace(aim_space[h], floor_space, when, &aim); xrLocateSpace(grip_space[h], floor_space, when, &grip);
        if ((aim.locationFlags & TRACKED) == TRACKED && (grip.locationFlags & TRACKED) == TRACKED) {
            in->hand[h] = from_xr(&aim.pose);
            in->hand[h].p[0] = grip.pose.position.x; in->hand[h].p[1] = grip.pose.position.y; in->hand[h].p[2] = grip.pose.position.z;
        }
        float amp = 0; int ms = 0;
        pthread_mutex_lock(&lock);
        amp = haptic_req[h].strength; ms = haptic_req[h].ms;
        haptic_req[h].strength = 0; haptic_req[h].ms = 0;
        pthread_mutex_unlock(&lock);
        if (amp > 0.01f && ms > 0) {
            XrHapticVibration vib = { XR_TYPE_HAPTIC_VIBRATION, .duration = (XrDuration)ms * 1000000LL, .frequency = XR_FREQUENCY_UNSPECIFIED, .amplitude = amp };
            XrHapticActionInfo hi = { XR_TYPE_HAPTIC_ACTION_INFO, .action = act[ACT_HAPTIC], .subactionPath = hand_path[h] };
            xrApplyHapticFeedback(session, &hi, (const XrHapticBaseHeader *)&vib);
        }
    }
}

/* ---- headset ---- */
PFNGLDRAWELEMENTSINSTANCEDBASEVERTEXEXTPROC g_draw_from;

static void egl_init(void) {
    display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    eglInitialize(display, 0, 0);
    const EGLint want[] = { EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT, EGL_NONE };
    const EGLint version[] = { EGL_CONTEXT_MAJOR_VERSION, 3, EGL_CONTEXT_MINOR_VERSION, 1, EGL_NONE }, small[] = { EGL_WIDTH, 16, EGL_HEIGHT, 16, EGL_NONE };
    EGLint n = 0;
    eglChooseConfig(display, want, &config, 1, &n);
    context = eglCreateContext(display, config, EGL_NO_CONTEXT, version);
    EGLSurface s = eglCreatePbufferSurface(display, config, small);
    if (!n || !context || !eglMakeCurrent(display, s, s, context)) { fprintf(stderr, "this device cannot give an OpenGL ES 3.1 context (EGL error %x)\n", eglGetError()); exit(7); }
    printf("graphics: %s, %s\n", glGetString(GL_RENDERER), glGetString(GL_VERSION));
}

static int has_gl(const char *name) {
    GLint n; glGetIntegerv(GL_NUM_EXTENSIONS, &n);
    for (GLint i = 0; i < n; i++) if (!strcmp((const char *)glGetStringi(GL_EXTENSIONS, (GLuint)i), name)) return 1;
    return 0;
}

static int load_draw_from(void) {
    GLint major, minor; glGetIntegerv(GL_MAJOR_VERSION, &major); glGetIntegerv(GL_MINOR_VERSION, &minor);
    const char *name = major > 3 || minor >= 2 ? "glDrawElementsInstancedBaseVertex"
        : has_gl("GL_EXT_draw_elements_base_vertex") ? "glDrawElementsInstancedBaseVertexEXT"
        : has_gl("GL_OES_draw_elements_base_vertex") ? "glDrawElementsInstancedBaseVertexOES" : 0;
    if (name) g_draw_from = (PFNGLDRAWELEMENTSINSTANCEDBASEVERTEXEXTPROC)eglGetProcAddress(name);
    return g_draw_from != 0;
}

static void instance_init(void) {
    PFN_xrInitializeLoaderKHR xrInitializeLoaderKHR = 0;
    XR(xrGetInstanceProcAddr(XR_NULL_HANDLE, "xrInitializeLoaderKHR", (PFN_xrVoidFunction *)&xrInitializeLoaderKHR));
    XrLoaderInitInfoAndroidKHR loader = { XR_TYPE_LOADER_INIT_INFO_ANDROID_KHR, .applicationVM = app->activity->vm, .applicationContext = app->activity->clazz };
    XR(xrInitializeLoaderKHR((const XrLoaderInitInfoBaseHeaderKHR *)&loader));

    XrExtensionProperties have[256]; u32 n = 0;
    for (int i = 0; i < 256; i++) have[i] = (XrExtensionProperties){ XR_TYPE_EXTENSION_PROPERTIES };
    XR(xrEnumerateInstanceExtensionProperties(0, 0, &n, 0));
    if (n > 256) n = 256;
    XR(xrEnumerateInstanceExtensionProperties(0, n, &n, have));
    const char *use[8] = { XR_KHR_ANDROID_CREATE_INSTANCE_EXTENSION_NAME, XR_KHR_OPENGL_ES_ENABLE_EXTENSION_NAME }; u32 uses = 2;
    struct { const char *name; int *flag; } optional[] = { { XR_FB_PASSTHROUGH_EXTENSION_NAME, &has_passthrough }, { XR_FB_DISPLAY_REFRESH_RATE_EXTENSION_NAME, &has_rate },
        { XR_EXT_PERFORMANCE_SETTINGS_EXTENSION_NAME, &has_levels }, { XR_KHR_ANDROID_THREAD_SETTINGS_EXTENSION_NAME, &has_threads } };
    for (u32 k = 0; k < 4; k++) for (u32 i = 0; i < n; i++) if (!strcmp(have[i].extensionName, optional[k].name)) { *optional[k].flag = 1; use[uses++] = optional[k].name; break; }

    XrInstanceCreateInfoAndroidKHR android = { XR_TYPE_INSTANCE_CREATE_INFO_ANDROID_KHR, .applicationVM = app->activity->vm, .applicationActivity = app->activity->clazz };
    XrInstanceCreateInfo i = { XR_TYPE_INSTANCE_CREATE_INFO, .next = &android, .applicationInfo = { .applicationName = "Super Monkey Ball AR", .engineName = "none", .apiVersion = XR_API_VERSION_1_0 }, .enabledExtensionCount = uses, .enabledExtensionNames = use };
    XR(xrCreateInstance(&i, &instance));
    XrSystemGetInfo s = { XR_TYPE_SYSTEM_GET_INFO, .formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY };
    XR(xrGetSystem(instance, &s, &system_id));
}

static void session_init(void) {
    FUNCTION(xrGetOpenGLESGraphicsRequirementsKHR);
    XrGraphicsRequirementsOpenGLESKHR need = { XR_TYPE_GRAPHICS_REQUIREMENTS_OPENGL_ES_KHR };
    XR(xrGetOpenGLESGraphicsRequirementsKHR(instance, system_id, &need));
    XrGraphicsBindingOpenGLESAndroidKHR gl = { XR_TYPE_GRAPHICS_BINDING_OPENGL_ES_ANDROID_KHR, .display = display, .config = config, .context = context };
    XrSessionCreateInfo i = { XR_TYPE_SESSION_CREATE_INFO, .next = &gl, .systemId = system_id };
    XR(xrCreateSession(instance, &i, &session));

    XrReferenceSpaceCreateInfo r = { XR_TYPE_REFERENCE_SPACE_CREATE_INFO, .referenceSpaceType = XR_REFERENCE_SPACE_TYPE_STAGE, .poseInReferenceSpace = { .orientation = { 0, 0, 0, 1 } } };
    if (XR_FAILED(xrCreateReferenceSpace(session, &r, &floor_space))) {
        r.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL; r.poseInReferenceSpace.position.y = -1.62f;
        XR(xrCreateReferenceSpace(session, &r, &floor_space));
    }

    XrViewConfigurationView v[2] = { { XR_TYPE_VIEW_CONFIGURATION_VIEW }, { XR_TYPE_VIEW_CONFIGURATION_VIEW } }; u32 n;
    XR(xrEnumerateViewConfigurationViews(instance, system_id, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, 2, &n, v));
    float scale = getenv("NF_SCALE") ? (float)atof(getenv("NF_SCALE")) : 1;
    g_eye_w = (int)((float)v[0].recommendedImageRectWidth * scale) & ~7; g_eye_h = (int)((float)v[0].recommendedImageRectHeight * scale) & ~7;
    XrSwapchainCreateInfo c = { XR_TYPE_SWAPCHAIN_CREATE_INFO, .usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_TRANSFER_DST_BIT, .format = GL_SRGB8_ALPHA8,
        .sampleCount = 1, .width = (u32)(2 * g_eye_w), .height = (u32)g_eye_h, .faceCount = 1, .arraySize = 1, .mipCount = 1 };
    XR(xrCreateSwapchain(session, &c, &chain));
    XR(xrEnumerateSwapchainImages(chain, 0, &n, 0));
    images = calloc(n, sizeof *images);
    for (u32 k = 0; k < n; k++) images[k].type = XR_TYPE_SWAPCHAIN_IMAGE_OPENGL_ES_KHR;
    XR(xrEnumerateSwapchainImages(chain, n, &n, (XrSwapchainImageBaseHeader *)images));
    glGenFramebuffers(1, &chain_fbo);
    printf("each eye is %d by %d\n", g_eye_w, g_eye_h);

    if (has_passthrough) {
        FUNCTION(xrCreatePassthroughFB); FUNCTION(xrCreatePassthroughLayerFB);
        XrPassthroughFB p;
        XrPassthroughCreateInfoFB pi = { XR_TYPE_PASSTHROUGH_CREATE_INFO_FB, .flags = XR_PASSTHROUGH_IS_RUNNING_AT_CREATION_BIT_FB };
        has_passthrough = XR_SUCCEEDED(xrCreatePassthroughFB(session, &pi, &p));
        if (has_passthrough) {
            XrPassthroughLayerCreateInfoFB l = { XR_TYPE_PASSTHROUGH_LAYER_CREATE_INFO_FB, .passthrough = p, .flags = XR_PASSTHROUGH_IS_RUNNING_AT_CREATION_BIT_FB, .purpose = XR_PASSTHROUGH_LAYER_PURPOSE_RECONSTRUCTION_FB };
            has_passthrough = XR_SUCCEEDED(xrCreatePassthroughLayerFB(session, &l, &passthrough_layer));
        }
        printf("passthrough %s\n", has_passthrough ? "ready" : "refused");
    }
}

static void session_begin(void) {
    XrSessionBeginInfo b = { XR_TYPE_SESSION_BEGIN_INFO, .primaryViewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO };
    XR(xrBeginSession(session, &b));
    running = 1;
    if (has_rate) {
        FUNCTION(xrRequestDisplayRefreshRateFB);
        float rate = getenv("NF_RATE") ? (float)atof(getenv("NF_RATE")) : 120;
        if (XR_FAILED(xrRequestDisplayRefreshRateFB(session, rate))) {
            printf("the headset refused %.0f Hz\n", rate);
            if (!getenv("NF_RATE") && rate > 90) xrRequestDisplayRefreshRateFB(session, 90);
        }
    }
    if (has_levels) {
        FUNCTION(xrPerfSettingsSetPerformanceLevelEXT);
        xrPerfSettingsSetPerformanceLevelEXT(session, XR_PERF_SETTINGS_DOMAIN_CPU_EXT, XR_PERF_SETTINGS_LEVEL_SUSTAINED_HIGH_EXT);
        xrPerfSettingsSetPerformanceLevelEXT(session, XR_PERF_SETTINGS_DOMAIN_GPU_EXT, XR_PERF_SETTINGS_LEVEL_SUSTAINED_HIGH_EXT);
    }
    if (has_threads) {
        FUNCTION(xrSetAndroidApplicationThreadKHR);
        xrSetAndroidApplicationThreadKHR(session, XR_ANDROID_THREAD_TYPE_RENDERER_MAIN_KHR, (u32)gettid());
    }
}

static void xr_events(void) {
    for (;;) {
        XrEventDataBuffer e = { XR_TYPE_EVENT_DATA_BUFFER };
        if (xrPollEvent(instance, &e) != XR_SUCCESS) return;
        if (e.type == XR_TYPE_EVENT_DATA_REFERENCE_SPACE_CHANGE_PENDING) { pthread_mutex_lock(&lock); latest.recentre = 1; pthread_mutex_unlock(&lock); }
        if (e.type != XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED) continue;
        XrSessionState s = ((XrEventDataSessionStateChanged *)&e)->state;
        printf("session state %d\n", s);
        pthread_mutex_lock(&lock);
        focused = s == XR_SESSION_STATE_FOCUSED;
        pthread_cond_broadcast(&changed);
        pthread_mutex_unlock(&lock);
        if (s == XR_SESSION_STATE_READY) session_begin();
        else if (s == XR_SESSION_STATE_STOPPING) { running = 0; XR(xrEndSession(session)); }
        else if (s == XR_SESSION_STATE_EXITING || s == XR_SESSION_STATE_LOSS_PENDING) exit(0);
    }
}

/* Row 0 of the picture is its top; the headset expects the bottom. The picture already holds display values, so no conversion. */
static void to_headset(const List *l, unsigned fbo, int w, int h) {
    u32 i;
    XR(xrAcquireSwapchainImage(chain, 0, &i));
    XrSwapchainImageWaitInfo wait = { XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO, .timeout = XR_INFINITE_DURATION };
    XR(xrWaitSwapchainImage(chain, &wait));
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, chain_fbo);
    glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, images[i].image, 0);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, fbo);
    glBlitFramebuffer(0, 0, w, h, 0, h, w, 0, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    XR(xrReleaseSwapchainImage(chain, 0));
}

static List *current;
static List notice;
static u32 fresh, repeated, dropped;
static double fresh_time, fresh_dt = 1.0 / 30.0;
static float move_vel[3];       /* tracking-space locomotion velocity (m/s) for 90Hz geometry interpolation */

/* Draws everything the game has finished since last time, or the last frame again, from HEAD. */
static void draw_newest(const Pose *head) {
    List *todo[4]; int n;
    pthread_mutex_lock(&lock);
    n = pendings; memcpy(todo, pending, sizeof todo); pendings = 0;
    pthread_cond_broadcast(&changed);
    pthread_mutex_unlock(&lock);
    double now = seconds();
    for (int i = 0; i < n; i++) {
        int last = i == n - 1;
        if (last) {
            if (current && current->stereo && todo[i]->stereo && fresh_time > 0) {
                double dt = now - fresh_time;
                if (dt > 0.008 && dt < 0.08) {
                    float dp[3];
                    for (int k = 0; k < 3; k++) dp[k] = todo[i]->world_p[k] - current->world_p[k];
                    float d2 = dp[0] * dp[0] + dp[1] * dp[1] + dp[2] * dp[2];
                    if (d2 < 0.36f) {
                        for (int k = 0; k < 3; k++) {
                            float proj = dp[0] * todo[i]->world_m[k][0] + dp[1] * todo[i]->world_m[k][1] + dp[2] * todo[i]->world_m[k][2];
                            move_vel[k] = move_vel[k] * 0.35f + (float)(proj / dt) * 0.65f;
                        }
                        fresh_dt = fresh_dt * 0.7 + dt * 0.3;
                    } else memset(move_vel, 0, sizeof move_vel);
                } else memset(move_vel, 0, sizeof move_vel);
            } else memset(move_vel, 0, sizeof move_vel);
            fresh_time = now;
        }
        Pose seen = play_tracked(&todo[i]->centre, head);
        if (last || todo[i]->copies) gpu_draw(todo[i], &seen, 0, last ? to_headset : 0); else gpu_skip(todo[i]);
        if (last) fresh++; else dropped++;
        if (current) {
            list_reset(current);
            pthread_mutex_lock(&lock);
            spare[spares++] = current;
            pthread_cond_broadcast(&changed);
            pthread_mutex_unlock(&lock);
        }
        current = todo[i];
    }
    if (n || !current) return;
    Pose seen = play_tracked(&current->centre, head);
    if (current->stereo && fresh_time > 0) {
        double dt = now - fresh_time;
        double cap = fresh_dt * 1.1;
        if (cap > 0.04) cap = 0.04;
        if (dt > 0 && dt < cap) for (int k = 0; k < 3; k++) seen.p[k] += move_vel[k] * (float)dt;
    }
    gpu_draw(current, &seen, 1, to_headset);
    repeated++;
}

static void frame(const char *problem) {
    static int located, started;
    static double told, busy; static u32 frames;
    XrFrameState fs = { XR_TYPE_FRAME_STATE };
    XR(xrWaitFrame(session, 0, &fs));
    XR(xrBeginFrame(session, 0));
    double from = seconds();

    XrViewLocateInfo li = { XR_TYPE_VIEW_LOCATE_INFO, .viewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, .displayTime = fs.predictedDisplayTime, .space = floor_space };
    XrViewState vs = { XR_TYPE_VIEW_STATE };
    XrView v[2] = { { XR_TYPE_VIEW }, { XR_TYPE_VIEW } }; u32 n;
    static Pose head; static XrQuaternionf turned;
    XR(xrLocateViews(session, &li, &vs, 2, &n, v));
    if ((vs.viewStateFlags & XR_VIEW_STATE_ORIENTATION_VALID_BIT) && (vs.viewStateFlags & XR_VIEW_STATE_POSITION_VALID_BIT)) {
        Pose e[2] = { from_xr(&v[0].pose), from_xr(&v[1].pose) };
        turned = v[0].pose.orientation;
        head = e[0];
        for (int i = 0; i < 3; i++) head.p[i] = (e[0].p[i] + e[1].p[i]) / 2;
        pthread_mutex_lock(&lock);
        for (int k = 0; k < 2; k++) {
            view_x[k] = 0;
            for (int i = 0; i < 3; i++) view_x[k] += (e[k].p[i] - head.p[i]) * head.m[0][i];
            view_fov[k] = (Fov){ -tanf(v[k].fov.angleLeft), tanf(v[k].fov.angleRight), tanf(v[k].fov.angleUp), -tanf(v[k].fov.angleDown) };
        }
        if (!located) latest.hand[0] = latest.hand[1] = head, latest.recentre = 1;
        latest.head = head;
        pthread_mutex_unlock(&lock);
        located = 1;
    }
    VrInput in;
    pthread_mutex_lock(&lock); in = latest; pthread_mutex_unlock(&lock);
    read_controllers(&in, fs.predictedDisplayTime);
    pthread_mutex_lock(&lock); in.recentre = latest.recentre; latest = in; pthread_mutex_unlock(&lock);

    if (located && !started) {
        started = 1;
        if (problem) {
            message_draw(&notice.ui, problem);
            notice.shown = 1;
            notice.centre = (Centre){ { head.p[0], head.p[1], head.p[2] }, atan2f(head.m[0][2], head.m[0][0]) };
            memcpy(notice.fov, view_fov, sizeof view_fov); memcpy(notice.eye_x, view_x, sizeof view_x);
            current = &notice;
        } else start_game();
    }

    XrCompositionLayerProjectionView pv[2];
    XrCompositionLayerProjection game = { XR_TYPE_COMPOSITION_LAYER_PROJECTION, .space = floor_space, .viewCount = 2, .views = pv };
    XrCompositionLayerPassthroughFB room = { XR_TYPE_COMPOSITION_LAYER_PASSTHROUGH_FB, .flags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT, .layerHandle = passthrough_layer };
    const XrCompositionLayerBaseHeader *layers[2]; u32 count = 0;
    if (fs.shouldRender && located) {
        draw_newest(&head);
        if (current) {
            for (int k = 0; k < 2; k++) {
                Fov f = current->fov[k];
                XrPosef at = { turned, { head.p[0] + current->eye_x[k] * head.m[0][0], head.p[1] + current->eye_x[k] * head.m[0][1], head.p[2] + current->eye_x[k] * head.m[0][2] } };
                pv[k] = (XrCompositionLayerProjectionView){ XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW, .pose = at, .fov = { -atanf(f.left), atanf(f.right), atanf(f.up), -atanf(f.down) },
                    .subImage = { chain, { { k * g_eye_w, 0 }, { g_eye_w, g_eye_h } }, 0 } };
            }
            if (!current->stereo || vr_passthrough()) {
                if (has_passthrough) layers[count++] = (const XrCompositionLayerBaseHeader *)&room;
                game.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
            }
            layers[count++] = (const XrCompositionLayerBaseHeader *)&game;
        }
    }
    XrFrameEndInfo end = { XR_TYPE_FRAME_END_INFO, .displayTime = fs.predictedDisplayTime, .environmentBlendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE, .layerCount = count, .layers = layers };
    XR(xrEndFrame(session, &end));

    double now = seconds();
    busy += now - from; frames++;
    if (now - told > 10) {
        if (told > 0) printf("last %.0f s: %.1f headset frames a second, %.1f new game frames a second, %u redrawn, %u dropped, %.2f ms of drawing calls each\n", now - told, frames / (now - told), fresh / (now - told), repeated, dropped, busy / frames * 1000);
        GLenum bad = glGetError();
        if (bad) { printf("graphics error 0x%x\n", bad); for (int i = 0; i < 8 && glGetError(); i++) {} }
        told = now; busy = 0; frames = fresh = repeated = dropped = 0;
    }
}

/* options.txt beside the disc folder: one NAME=VALUE per line, the same names the Mac test harness reads from its environment. */
static void read_options(void) {
    char p[440], line[600];
    snprintf(p, sizeof p, "%s/options.txt", save_dir);
    FILE *f = fopen(p, "r");
    if (!f) return;
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        char *v = strchr(line, '=');
        if (v) { *v = 0; setenv(line, v + 1, 1); }
    }
    fclose(f);
}

void android_main(struct android_app *a) {
    app = a;
    char p[500];
    snprintf(save_dir, sizeof save_dir, "%s", a->activity->externalDataPath);
    snprintf(disc_dir, sizeof disc_dir, "%s/disc", save_dir);
    snprintf(handoff, sizeof handoff, "%s/handoff.bin", save_dir);
    snprintf(p, sizeof p, "%s/log.txt", save_dir);
    if (freopen(p, "w", stdout)) { dup2(fileno(stdout), fileno(stderr)); setvbuf(stdout, 0, _IOLBF, 0); }
    setenv("NF_FRAMES", "2000000000", 1);
    atexit(leave);
    read_options();
    setenv("SMB_VR", "1", 1); setenv("NF_VR", "1", 1); setenv("SMB_SAVE_DIR", save_dir, 1); setenv("NF_SAVE_DIR", save_dir, 1); setenv("NF_HANDOFF_FILE", handoff, 1);
    if (!access(handoff, R_OK)) setenv("NF_HANDOFF", "1", 1);
    g_vr = 1;
    for (int i = 1; i < 4; i++) spare[spares++] = &pool[i];
    list_reset(&pool[0]);

    egl_init();
    instance_init();
    session_init();
    actions_init();
    const char *problem = 0;
    snprintf(p, sizeof p, "%s/sys/main.dol", disc_dir);
    if (access(p, R_OK)) problem = "The game's files are not on this headset yet.\n \nCopy the disc folder from the computer to\nAndroid/data/local.monkeyball.ar/files/disc\nand start this app again.";
    if (!has_gl("GL_EXT_clip_cull_distance")) { fprintf(stderr, "no GL_EXT_clip_cull_distance\n"); problem = "This headset's graphics driver lacks a feature\nthis app needs: GL_EXT_clip_cull_distance."; }
    if (!load_draw_from()) { fprintf(stderr, "no glDrawElementsInstancedBaseVertex\n"); problem = "This headset's graphics driver lacks a feature\nthis app needs: base vertex drawing."; }
    if (has_gl("GL_EXT_sRGB_write_control")) glDisable(0x8DB9 /* GL_FRAMEBUFFER_SRGB_EXT */); else printf("no GL_EXT_sRGB_write_control: colours will look pale\n");
    gpu_init();
    audio_init();

    while (!a->destroyRequested) {
        struct android_poll_source *s; int events;
        while (ALooper_pollOnce(running ? 0 : 50, 0, &events, (void **)&s) >= 0) if (s) s->process(a, s);
        xr_events();
        pthread_mutex_lock(&lock); int again = restart; pthread_mutex_unlock(&lock);
        if (again) relaunch();
        if (running) frame(problem);
    }
    exit(0);
}
