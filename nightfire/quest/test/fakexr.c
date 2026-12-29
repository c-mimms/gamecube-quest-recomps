/* A stand-in for the headset's software, so the Quest app can run in an emulator. It takes the place of
   libopenxr_loader.so, moves a pretend head, and saves pictures of what it is handed to the app's files folder. */
#include <EGL/egl.h>
#include <GLES3/gl31.h>
#include <jni.h>
#define XR_USE_PLATFORM_ANDROID
#define XR_USE_GRAPHICS_API_OPENGL_ES
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define API XRAPI_ATTR XrResult XRAPI_CALL
#define HANDLE(T) ((T)(uintptr_t)1)
static GLuint image[3], reader;
static uint32_t width, height, next_image, frames;
static int state;
static XrPath paths; static char names[64][100];
static XrTime now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1000000000ll + t.tv_nsec; }
static float number(const char *name, float other) { return getenv(name) ? (float)atof(getenv(name)) : other; }
static float yaw(void) { float a = number("NF_FAKE_YAW", 0) * 0.0174533f; return (float)frames < number("NF_FAKE_TURN", 0) ? 0 : a; }

/* NF_FAKE_INPUT=FRAME:HOLD:PATH=VALUE,... where PATH is an OpenXR name such as right/input/a/click (sticks: PATH/x or PATH/y). */
static struct { XrAction action; const char *path; } bound[64];
static int bounds;
static float value(const XrActionStateGetInfo *g, const char *axis) {
    for (int i = 0; i < bounds; i++) {
        if (bound[i].action != g->action || strncmp(bound[i].path, names[g->subactionPath - 1], strlen(names[g->subactionPath - 1]))) continue;
        char want[120]; snprintf(want, sizeof want, "%s%s", bound[i].path + strlen("/user/hand/"), axis);
        for (const char *p = getenv("NF_FAKE_INPUT"); p && *p; p = strchr(p, ',') ? strchr(p, ',') + 1 : 0) {
            unsigned from, hold; char name[100]; float v;
            if (sscanf(p, "%u:%u:%99[^=]=%f", &from, &hold, name, &v) == 4 && frames >= from && frames < from + hold && !strcmp(name, want)) return v;
        }
    }
    return 0;
}

API xrInitializeLoaderKHR(const XrLoaderInitInfoBaseHeaderKHR *i) { return XR_SUCCESS; }
API xrResultToString(XrInstance i, XrResult r, char *o) { sprintf(o, "%d", r); return XR_SUCCESS; }
API xrEnumerateInstanceExtensionProperties(const char *layer, uint32_t cap, uint32_t *n, XrExtensionProperties *p) {
    static const char *e[] = { XR_KHR_ANDROID_CREATE_INSTANCE_EXTENSION_NAME, XR_KHR_OPENGL_ES_ENABLE_EXTENSION_NAME, XR_FB_PASSTHROUGH_EXTENSION_NAME };
    *n = 3;
    for (uint32_t i = 0; i < 3 && i < cap; i++) strcpy(p[i].extensionName, e[i]);
    return XR_SUCCESS;
}
API xrCreateInstance(const XrInstanceCreateInfo *i, XrInstance *o) { *o = HANDLE(XrInstance); return XR_SUCCESS; }
API xrGetSystem(XrInstance i, const XrSystemGetInfo *g, XrSystemId *o) { *o = 1; return XR_SUCCESS; }
API xrGetOpenGLESGraphicsRequirementsKHR(XrInstance i, XrSystemId s, XrGraphicsRequirementsOpenGLESKHR *r) { return XR_SUCCESS; }
API xrCreateSession(XrInstance i, const XrSessionCreateInfo *c, XrSession *o) { *o = HANDLE(XrSession); return XR_SUCCESS; }
API xrBeginSession(XrSession s, const XrSessionBeginInfo *b) { return XR_SUCCESS; }
API xrEndSession(XrSession s) { return XR_SUCCESS; }
API xrCreateReferenceSpace(XrSession s, const XrReferenceSpaceCreateInfo *c, XrSpace *o) { *o = HANDLE(XrSpace); return XR_SUCCESS; }
API xrEnumerateViewConfigurationViews(XrInstance i, XrSystemId s, XrViewConfigurationType t, uint32_t cap, uint32_t *n, XrViewConfigurationView *v) {
    *n = 2;
    for (int k = 0; k < 2; k++) v[k].recommendedImageRectWidth = 840, v[k].recommendedImageRectHeight = 880;
    return XR_SUCCESS;
}
API xrCreateSwapchain(XrSession s, const XrSwapchainCreateInfo *c, XrSwapchain *o) {
    width = c->width; height = c->height; *o = HANDLE(XrSwapchain);
    glGenTextures(3, image); glGenFramebuffers(1, &reader);
    for (int i = 0; i < 3; i++) { glBindTexture(GL_TEXTURE_2D, image[i]); glTexStorage2D(GL_TEXTURE_2D, 1, (GLenum)c->format, (int)width, (int)height); }
    return glGetError() ? XR_ERROR_RUNTIME_FAILURE : XR_SUCCESS;
}
API xrEnumerateSwapchainImages(XrSwapchain c, uint32_t cap, uint32_t *n, XrSwapchainImageBaseHeader *o) {
    *n = 3;
    for (uint32_t i = 0; i < cap; i++) ((XrSwapchainImageOpenGLESKHR *)o)[i].image = image[i];
    return XR_SUCCESS;
}
API xrAcquireSwapchainImage(XrSwapchain c, const XrSwapchainImageAcquireInfo *a, uint32_t *o) { *o = next_image = (next_image + 1) % 3; return XR_SUCCESS; }
API xrWaitSwapchainImage(XrSwapchain c, const XrSwapchainImageWaitInfo *w) { return XR_SUCCESS; }
API xrReleaseSwapchainImage(XrSwapchain c, const XrSwapchainImageReleaseInfo *r) {
    static GLsync last;
    static XrTime waited; static int releases;
    XrTime from = now();
    if (last) { glClientWaitSync(last, GL_SYNC_FLUSH_COMMANDS_BIT, 1000000000); glDeleteSync(last); }
    waited += now() - from;
    if (++releases % 100 == 0) { printf("waited %.1f ms a frame for the graphics chip\n", (double)waited / 1e8); waited = 0; }
    last = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    glFlush();
    return XR_SUCCESS;
}

API xrCreatePassthroughFB(XrSession s, const XrPassthroughCreateInfoFB *c, XrPassthroughFB *o) { *o = HANDLE(XrPassthroughFB); return XR_SUCCESS; }
API xrCreatePassthroughLayerFB(XrSession s, const XrPassthroughLayerCreateInfoFB *c, XrPassthroughLayerFB *o) { *o = HANDLE(XrPassthroughLayerFB); return XR_SUCCESS; }

API xrPollEvent(XrInstance i, XrEventDataBuffer *e) {
    static const XrSessionState order[] = { XR_SESSION_STATE_IDLE, XR_SESSION_STATE_READY, XR_SESSION_STATE_SYNCHRONIZED, XR_SESSION_STATE_VISIBLE, XR_SESSION_STATE_FOCUSED };
    static const uint32_t from[] = { 0, 0, 1, 2, 3 };
    if (state == 5 || frames < from[state]) return XR_EVENT_UNAVAILABLE;
    *(XrEventDataSessionStateChanged *)e = (XrEventDataSessionStateChanged){ XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED, 0, HANDLE(XrSession), order[state++], now() };
    return XR_SUCCESS;
}

API xrStringToPath(XrInstance i, const char *s, XrPath *o) {
    for (XrPath p = 0; p < paths; p++) if (!strcmp(names[p], s)) { *o = p + 1; return XR_SUCCESS; }
    strcpy(names[paths], s); *o = ++paths; return XR_SUCCESS;
}
API xrCreateActionSet(XrInstance i, const XrActionSetCreateInfo *c, XrActionSet *o) { *o = HANDLE(XrActionSet); return XR_SUCCESS; }
API xrCreateAction(XrActionSet s, const XrActionCreateInfo *c, XrAction *o) { static uintptr_t n; *o = (XrAction)++n; return XR_SUCCESS; }
API xrSuggestInteractionProfileBindings(XrInstance i, const XrInteractionProfileSuggestedBinding *b) {
    for (uint32_t k = 0; k < b->countSuggestedBindings; k++) { bound[bounds].action = b->suggestedBindings[k].action; bound[bounds++].path = names[b->suggestedBindings[k].binding - 1]; }
    return XR_SUCCESS;
}
API xrAttachSessionActionSets(XrSession s, const XrSessionActionSetsAttachInfo *a) { return XR_SUCCESS; }
API xrCreateActionSpace(XrSession s, const XrActionSpaceCreateInfo *c, XrSpace *o) { *o = (XrSpace)(uintptr_t)(!strcmp(names[c->subactionPath - 1], "/user/hand/left") ? 2 : 3); return XR_SUCCESS; }
API xrSyncActions(XrSession s, const XrActionsSyncInfo *i) { return state == 5 ? XR_SUCCESS : XR_SESSION_NOT_FOCUSED; }
API xrGetActionStateVector2f(XrSession s, const XrActionStateGetInfo *g, XrActionStateVector2f *o) { o->isActive = 1; o->currentState.x = value(g, "/x"); o->currentState.y = value(g, "/y"); return XR_SUCCESS; }
API xrGetActionStateFloat(XrSession s, const XrActionStateGetInfo *g, XrActionStateFloat *o) { o->isActive = 1; o->currentState = value(g, ""); return XR_SUCCESS; }
API xrGetActionStateBoolean(XrSession s, const XrActionStateGetInfo *g, XrActionStateBoolean *o) { o->isActive = 1; o->currentState = value(g, "") > 0.5f; return XR_SUCCESS; }
API xrLocateSpace(XrSpace s, XrSpace base, XrTime t, XrSpaceLocation *o) {
    o->locationFlags = XR_SPACE_LOCATION_POSITION_VALID_BIT | XR_SPACE_LOCATION_ORIENTATION_VALID_BIT;
    o->pose = (XrPosef){ { 0, 0, 0, 1 }, { (uintptr_t)s == 2 ? -0.2f : 0.2f, 1.3f, -0.35f } };
    return XR_SUCCESS;
}

API xrWaitFrame(XrSession s, const XrFrameWaitInfo *w, XrFrameState *f) {
    static XrTime due;
    XrTime t = now();
    if (due < t) due = t; else usleep((useconds_t)((due - t) / 1000));
    due += 1000000000 / 90;
    f->predictedDisplayTime = due; f->shouldRender = state >= 4;
    return XR_SUCCESS;
}
API xrBeginFrame(XrSession s, const XrFrameBeginInfo *b) { return XR_SUCCESS; }
API xrLocateViews(XrSession s, const XrViewLocateInfo *l, XrViewState *o, uint32_t cap, uint32_t *n, XrView *v) {
    float a = yaw();
    o->viewStateFlags = XR_VIEW_STATE_ORIENTATION_VALID_BIT | XR_VIEW_STATE_POSITION_VALID_BIT;
    for (int k = 0; k < 2; k++) {
        float x = k ? 0.032f : -0.032f;
        v[k].pose = (XrPosef){ { 0, sinf(a / 2), 0, cosf(a / 2) }, { x * cosf(a), 1.6f, -x * sinf(a) } };
        v[k].fov = (XrFovf){ k ? -0.70f : -0.94f, k ? 0.94f : 0.70f, 0.77f, -0.96f };
    }
    return XR_SUCCESS;
}
API xrEndFrame(XrSession s, const XrFrameEndInfo *e) {
    GLenum bad = glGetError();
    if (bad) fprintf(stderr, "frame %u: OpenGL error %x\n", frames, bad);
    uint32_t every = getenv("NF_FAKE_EVERY") ? (uint32_t)atoi(getenv("NF_FAKE_EVERY")) : 150;
    if (++frames % every || !e->layerCount) return XR_SUCCESS;
    const XrCompositionLayerProjection *p = (const XrCompositionLayerProjection *)e->layers[e->layerCount - 1];
    printf("frame %u: %u layers, first type %d, last type %d flags %d, eye at %.3f %.3f %.3f\n", frames, e->layerCount, e->layers[0]->type, p->type, (int)p->layerFlags,
        p->views[0].pose.position.x, p->views[0].pose.position.y, p->views[0].pose.position.z);
    unsigned char *px = malloc(width * height * 4);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, reader);
    glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, image[next_image], 0);
    glReadPixels(0, 0, (int)width, (int)height, GL_RGBA, GL_UNSIGNED_BYTE, px);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    char name[500]; snprintf(name, sizeof name, "%s/f%06u.ppm", getenv("NF_SAVE_DIR"), frames);
    FILE *f = fopen(name, "wb");
    fprintf(f, "P6\n%u %u\n255\n", width, height);
    for (uint32_t y = height; y--;) for (uint32_t x = 0; x < width; x++) {
        const unsigned char *c = px + 4 * (y * width + x);
        unsigned char o[3]; for (int i = 0; i < 3; i++) { int v = c[i] + (p->layerFlags ? 255 - c[3] : 0) * (i == 1 ? 90 : 60) / 255; o[i] = v > 255 ? 255 : (unsigned char)v; }
        fwrite(o, 1, 3, f);
    }
    fclose(f); free(px);
    return XR_SUCCESS;
}

API xrGetInstanceProcAddr(XrInstance i, const char *name, PFN_xrVoidFunction *o) {
#define F(n) if (!strcmp(name, #n)) { *o = (PFN_xrVoidFunction)n; return XR_SUCCESS; }
    F(xrInitializeLoaderKHR) F(xrGetOpenGLESGraphicsRequirementsKHR) F(xrCreatePassthroughFB) F(xrCreatePassthroughLayerFB)
    *o = 0; return XR_ERROR_FUNCTION_UNSUPPORTED;
}
