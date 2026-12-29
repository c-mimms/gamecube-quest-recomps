/* Runs the game on Android with no headset and no graphics, to check the translated code and the host layer. */
#include "../../runtime/render.h"
#include "../../runtime/list.h"
#include <time.h>
#include <unistd.h>

int g_eye_w = 1280, g_eye_h = 1360;
static u32 lists, bytes;
static double started;
static double seconds(void) { struct timespec t; clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t); return (double)t.tv_sec + (double)t.tv_nsec / 1e9; }

u32 layout_stride(u32 l) {
    return 16 + (l & AT_PM ? 4u : 0) + (l & AT_NRM ? 12u : 0) + (l & AT_NBT ? 24u : 0) + (l & AT_C0 ? 4u : 0) + (l & AT_C1 ? 4u : 0) + (l & AT_TM ? 8u : 0) + (l >> AT_TC_SHIFT) * 16;
}
List *list_submit(List *l) { lists++; bytes += l->vtx.n; list_reset(l); return l; }
void platform_input(VrInput *in, u32 field) {
    memset(in, 0, sizeof *in);
    pose_from_text(&in->head, 0); pose_from_text(&in->hand[0], 0); pose_from_text(&in->hand[1], 0);
}
void platform_init(void) { started = seconds(); }
void platform_field(u32 frame) {
    if (frame % 100) return;
    double now = seconds();
    printf("field %u: %u lists, %u vertex bytes, %.2f ms of processor time per field\n", frame, lists, bytes, (now - started) * 10);
    started = now; lists = bytes = 0;
}
void platform_restart(void) { printf("restart wanted\n"); exit(0); }
int main(int argc, char **argv) { return game_run(argv[1]); }
