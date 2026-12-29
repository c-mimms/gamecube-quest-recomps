/* Game-specific hooks for Luigi's Mansion (USA, GLME01). */
#include "host.h"
#include "vr.h"

void o_80008d58(Cpu *restrict c);
void o_80009148(Cpu *restrict c);

/* JAudio BGM/stream ready poll: return ready immediately while JAudio DSP synthesis is stubbed. */
void hle_AudioReady(Cpu *c) {
    c->r[3] = 1;
}

/* Camera frustum-plane builder (0x80008d58): in VR/Dollhouse AR, widen all 6 culling planes
 * so multi-story rooms (like Foyer 1F+2F) and off-axis geometry are never culled by the 26-deg 4:3 FOV. */
void hle_CamFrustum(Cpu *c) {
    u32 cam = c->r[3];
    o_80008d58(c);
    if (g_vr && cam >= 0x80000000u && cam < 0x817ff000u) {
        u32 big_d = f2b(100000.0f);
        for (u32 i = 0; i < 6; i++) wr32(cam + 520u + i * 16u, big_d);
    }
}

/* Camera screen-bounds cull test (0x80009148): returns 1 if 3D point projects outside 640x480.
 * In VR/Dollhouse AR, always report on-screen (0) so actors/props never pop out at the edges. */
void hle_CamOffscreen(Cpu *c) {
    o_80009148(c);
    if (g_vr) c->r[3] = 0;
}
