#include "vr.h"
/* NF_PAD: comma-separated FIELD:BUTTONS_HEX[:HOLD_FIELDS[:SX:SY:CX:CY]] for scripted runs. Sticks are -127..127. */
static u8 axis(int v) { return (u8)(128 + v); }
void pad_read(Pad *p, u32 frame) {
    *p = (Pad){ 0, 128, 128, 128, 128, 0, 0 };
    if (g_vr) play_pad(p, frame);
    for (const char *s = getenv("NF_PAD"); s && *s; s = strchr(s, ',') ? strchr(s, ',') + 1 : 0) {
        unsigned at, b, hold = 6;
        int sx = 0, sy = 0, cx = 0, cy = 0;
        int n = sscanf(s, "%u:%x:%u:%d:%d:%d:%d", &at, &b, &hold, &sx, &sy, &cx, &cy);
        if (n < 2 || frame < at || frame >= at + hold) continue;
        p->buttons |= (u16)b;
        if (b & 0x20) p->r = 255;
        if (b & 0x40) p->l = 255;
        if (n > 3) { p->sx = axis(sx); p->sy = axis(sy); p->cx = axis(cx); p->cy = axis(cy); }
    }
}
