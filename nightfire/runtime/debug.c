/* Memory tools for finding game variables, all driven by environment variables:
   NF_DUMP=FIELD,FIELD,...  writes main memory to NF_SHOT_DIR/mFIELD.bin
   NF_POKE=FIELD:ADDR_HEX:VALUE_HEX,...  writes VALUE every field from FIELD on
   NF_MTX=FIELD  lists the projections and matrices used by the draws of the next frame */
#include "render.h"

#define RAM 0x01800000u
int g_mtx_log;
#ifdef WATCH_WRITES
extern u32 g_watch_write;
#endif

void debug_field(u32 frame) {
    for (const char *s = getenv("NF_DUMP"); s && *s; s = strchr(s, ',') ? strchr(s, ',') + 1 : 0)
        if ((u32)atoi(s) == frame) {
            char name[256]; snprintf(name, sizeof name, "%s/m%u.bin", getenv("NF_SHOT_DIR") ? getenv("NF_SHOT_DIR") : "build", frame);
            FILE *f = fopen(name, "wb");
            if (f) { fwrite(g_mem + 0x80000000u, 1, RAM, f); fclose(f); }
        }
    for (const char *s = getenv("NF_POKE"); s && *s; s = strchr(s, ',') ? strchr(s, ',') + 1 : 0) {
        u32 at, a, v;
        int once = *s == '=';
        if (sscanf(s + once, "%u:%x:%x", &at, &a, &v) == 3 && (once ? frame == at : frame >= at)) wr32(a, v);
    }
#ifdef WATCH_WRITES
    const char *w = getenv("NF_WATCH_WRITE");
    if (w && (u32)atoi(w) == frame) g_watch_write = (u32)strtoul(strchr(w, ':') + 1, 0, 16);
#endif
    const char *m = getenv("NF_MTX");
    if (m) { u32 at = (u32)atoi(m); g_mtx_log = frame >= at && frame < at + 2; }
}

void debug_draw(u32 pm, u32 count) {
    static u32 last_m[12], last_p[7], verts;
    if (!memcmp(last_m, g_xf + 4 * pm, 48) && !memcmp(last_p, g_xf + 0x1020, 28)) { verts += count; return; }
    if (verts) {
        printf("[mtx %u verts proj %u", verts, last_p[6]);
        for (int i = 0; i < 6; i++) { float f; memcpy(&f, last_p + i, 4); printf(" %g", f); }
        printf(" pos");
        for (int i = 0; i < 12; i++) { float f; memcpy(&f, last_m + i, 4); printf(" %g", f); }
        printf("]\n");
    }
    memcpy(last_m, g_xf + 4 * pm, 48); memcpy(last_p, g_xf + 0x1020, 28); verts = count;
}

#ifdef WATCH_WRITES
u32 g_watch_write;

/* NF_WATCH_WRITE=FIELD:ADDR_HEX prints each new guest backtrace that stores a word there from FIELD on. */
void watch_hit(u32 a, u32 v) {
    static u32 seen[64]; static int n;
    u32 key = g_cpu->lr ^ g_cpu->r[1];
    for (int i = 0; i < n; i++) if (seen[i] == key) return;
    if (n < 64) seen[n++] = key;
    printf("[write %08x = %08x, lr %08x]\n", a, v, g_cpu->lr);
    backtrace_guest(g_cpu);
}
#endif
