#include "host.h"
#include "funcs.h"

#define FRONT_END 0x07000048u

/* NF_LEVEL=07000005 starts that level instead of the front end. */
void hle_RequestLevel(Cpu *c) {
    static int used;
    const char *level = getenv("NF_LEVEL");
    if (level && !used && c->r[3] == FRONT_END) { used = 1; c->r[3] = (u32)strtoul(level, 0, 16); }
    o_8005b2ac(c);
}
