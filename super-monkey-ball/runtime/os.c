/* Guest threads as host fibers, plus exceptions, traps and debug output. */
#include "host.h"
#include <setjmp.h>
#include <sys/mman.h>
#include "funcs.h"
#include "rel_table.h"

extern const u32 g_table_base;
extern const u32 g_table_size;
int g_driving;

void os_select_elf(int driving) {
    (void)driving;
    g_driving = 0;
}

void fiber_swap(void **save_sp, void *load_sp);
__asm__(
    ".text\n.globl _fiber_swap\n.globl fiber_swap\n.p2align 2\n_fiber_swap:\nfiber_swap:\n"
    "sub sp, sp, #176\n"
    "stp x19, x20, [sp, #0]\nstp x21, x22, [sp, #16]\nstp x23, x24, [sp, #32]\n"
    "stp x25, x26, [sp, #48]\nstp x27, x28, [sp, #64]\nstp x29, x30, [sp, #80]\n"
    "stp d8, d9, [sp, #96]\nstp d10, d11, [sp, #112]\nstp d12, d13, [sp, #128]\nstp d14, d15, [sp, #144]\n"
    "mov x9, sp\nstr x9, [x0]\nmov sp, x1\n"
    "ldp x19, x20, [sp, #0]\nldp x21, x22, [sp, #16]\nldp x23, x24, [sp, #32]\n"
    "ldp x25, x26, [sp, #48]\nldp x27, x28, [sp, #64]\nldp x29, x30, [sp, #80]\n"
    "ldp d8, d9, [sp, #96]\nldp d10, d11, [sp, #112]\nldp d12, d13, [sp, #128]\nldp d14, d15, [sp, #144]\n"
    "add sp, sp, #176\nret\n");

#define FIBER_STACK (16u << 20)
#define MAX_FIBERS 64
typedef struct { u32 ctx; void *sp; u8 *stack; Cpu regs; int fresh; jmp_buf *exc; u32 exc_ctx; } Fiber;
static Fiber fibers[MAX_FIBERS];
static int current;
Cpu *g_cpu;

static void __attribute__((unused)) fiber_main(void) {
    Cpu *c = g_cpu;
    u32 ctx = fibers[current].ctx, pc = rd32(ctx + 408);
    memset(c, 0, sizeof *c);
    for (int i = 0; i < 32; i++) c->r[i] = rd32(ctx + 4 * i);
    for (int i = 0; i < 8; i++) c->gqr[i] = rd32(ctx + 420 + 4 * i);
    set_cr(c, rd32(ctx + 128), 0xff);
    c->lr = rd32(ctx + 132);
    c->msr = rd32(ctx + 412);
    u32 ret = c->lr;
    if (g_verbose) printf("[thread %08x starts at %08x]\n", ctx, pc);
    guest_call(c, pc);
    guest_call(c, ret);
    guest_trap(c, ret, "thread ran off its end");
}

static void switch_to(Cpu *c, int n) {
    int from = current;
    fibers[from].regs = *c;
    current = n;
    if (fibers[n].fresh) fibers[n].fresh = 0; else *c = fibers[n].regs;
    fiber_swap(&fibers[from].sp, fibers[n].sp);
    *c = fibers[current].regs;
}

static void name_current(void) {
    if (!fibers[current].ctx) fibers[current].ctx = rd32(0x800000e4);
}

void hle_OSInitContext(Cpu *c) {
    (void)c;
}

void hle_OSSaveContext(Cpu *c) {
    name_current();
    o_800c3728(c);
}

void hle_OSLoadContext(Cpu *c) {
    u32 ctx = c->r[3];
    if (fibers[current].exc && ctx == fibers[current].exc_ctx) _longjmp(*fibers[current].exc, 1);
    if (ctx != fibers[current].ctx) {
        int n = 0;
        while (n < MAX_FIBERS && (!fibers[n].ctx || fibers[n].ctx != ctx)) n++;
        if (n == MAX_FIBERS) {
            fprintf(stderr, "OSLoadContext unknown ctx=%08x current=%d(%08x)\n", ctx, current, fibers[current].ctx);
            guest_trap(c, ctx, "resuming an unknown context");
        }
        switch_to(c, n);
    }
    if (fibers[current].exc) _longjmp(*fibers[current].exc, 1);
}

static void take_exception(Cpu *c, int n) {
    static u32 none;
    Cpu saved = *c;
    name_current();
    u32 ctx = rd32(0x800000d4), handler = rd32(0x80003000 + 4 * n);
    if (!ctx || !handler) { if (!none++) printf("[interrupt with no handler]\n"); return; }
    for (int i = 0; i < 32; i++) wr32(ctx + 4 * i, c->r[i]);
    wr32(ctx + 128, get_cr(c)); wr32(ctx + 132, c->lr); wr32(ctx + 136, c->ctr); wr32(ctx + 140, get_xer(c));
    wr32(ctx + 408, c->lr); wr32(ctx + 412, c->msr);
    for (int i = 0; i < 8; i++) wr32(ctx + 420 + 4 * i, c->gqr[i]);
    wr16(ctx + 418, rd16(ctx + 418) | 2);
    c->msr &= ~0x8000u;
    c->r[1] -= 512;
    c->r[3] = (u32)n;
    c->r[4] = ctx;
    jmp_buf leave, *prev_exc = fibers[current].exc;
    u32 prev_ctx = fibers[current].exc_ctx;
    fibers[current].exc = &leave;
    fibers[current].exc_ctx = ctx;
    if (!_setjmp(leave)) guest_call(c, handler);
    fibers[current].exc = prev_exc;
    fibers[current].exc_ctx = prev_ctx;
    wr16(ctx + 418, rd16(ctx + 418) & ~2u);
    *c = saved;
}

void poll_irq(Cpu *c) {
    hw_tick();
    while ((c->msr & 0x8000) && pi_pending()) take_exception(c, 4);
    if ((c->msr & 0x8000) && (c->irq & 1)) { c->irq &= ~1u; take_exception(c, 8); }
}

void guest_syscall(Cpu *c, u32 pc) { (void)c; (void)pc; }
void guest_rfi(Cpu *c, u32 pc) { guest_trap(c, pc, "rfi"); }

void hle_OSLink(Cpu *c) {
    u32 mod = c->r[3];
    o_800c6b64(c);
    u32 id = rd32(mod);
    if (id < 16) {
        u32 nsec = rd32(mod + 12);
        u32 sec_info = rd32(mod + 16);
        if (nsec > 16) nsec = 16;
        for (u32 i = 0; i < nsec; i++) g_rel_sec[id][i] = rd32(sec_info + 8 * i) & ~1u;
        if (g_verbose) printf("[OSLink id=%u text=%08x bss=%08x]\n", id, g_rel_sec[id][1], nsec > 6 ? g_rel_sec[id][6] : 0);
    }
}

void hle_OSUnlink(Cpu *c) {
    /* Keep g_rel_sec[id] intact so a REL that unlinks itself can finish returning! */
    o_800c6f70(c);
}

void guest_call(Cpu *c, u32 a) {
    u32 i = (a - g_table_base) >> 2;
    if (LIKELY(i < g_table_size && g_table[i])) { g_table[i](c); return; }
    for (u32 m = 1; m < 16; m++) {
        u32 base = g_rel_sec[m][1], sz = g_rel_text_size[m];
        if (base && g_rel_tables[m] && a >= base && a < base + sz) {
            RelFn fn = g_rel_tables[m][(a - base) >> 2];
            if (fn) { fn(c); return; }
            break;
        }
    }
    guest_trap(c, a, "call to an address with no function");
}

void os_dump_fibers(void) {
    for (int i = 0; i < MAX_FIBERS; i++) {
        if (!fibers[i].ctx) continue;
        fprintf(stderr, "fiber %d ctx=%08x %s: ", i, fibers[i].ctx, i == current ? "(current)" : "");
        backtrace_guest(i == current ? g_cpu : &fibers[i].regs);
    }
}

void backtrace_guest(Cpu *c) {
    fprintf(stderr, "lr=%08x ctr=%08x r1=%08x r3=%08x r4=%08x r5=%08x r12=%08x r13=%08x thread=%08x\n", c->lr, c->ctr, c->r[1], c->r[3], c->r[4], c->r[5], c->r[12], c->r[13], rd32(0x800000e4));
    u32 sp = c->r[1];
    for (int i = 0; i < 24 && sp >= 0x80003000 && sp < 0x81800000; i++) {
        u32 next = rd32(sp);
        if (next <= sp || next >= 0x81800000) break;
        fprintf(stderr, "  %08x\n", rd32(next + 4));
        sp = next;
    }
}

void guest_trap(Cpu *c, u32 pc, const char *why) {
    static int seen;
    fprintf(stderr, "TRAP at %08x: %s\n", pc, why);
    backtrace_guest(c);
    if (getenv("NF_TRAP_CONTINUE") && ++seen < 50) return;
    fflush(stdout);
    exit(3);
}

void guest_format(Cpu *c, char *out, size_t cap, int gpr) {
    u32 fmt = c->r[gpr++], stack = c->r[1] + 8;
    int fpr = 1;
    size_t n = 0;
    for (u32 ch; (ch = rd8(fmt++)) && n + 1 < cap;) {
        if (ch != '%') { out[n++] = (char)ch; continue; }
        char spec[32]; int k = 0;
        spec[k++] = '%';
        while ((ch = rd8(fmt)) && !strchr("diouxXcspfgGeE%", (int)ch) && k < 28) { fmt++; if (ch != 'l' && ch != 'h') spec[k++] = (char)ch; }
        if (!ch) break;
        fmt++;
        spec[k++] = (char)ch; spec[k] = 0;
        if (ch == '%') { out[n++] = '%'; continue; }
        if (strchr("fgGeE", (int)ch)) {
            double d = fpr <= 8 ? c->f[fpr++] : 0;
            n += (size_t)snprintf(out + n, cap - n, spec, d);
        } else {
            u32 v = gpr <= 10 ? c->r[gpr++] : rd32((stack += 4) - 4);
            if (ch == 's') {
                char s[512]; int j = 0;
                for (u32 q; v && j < 511 && (q = rd8(v++));) s[j++] = (char)q;
                s[j] = 0;
                n += (size_t)snprintf(out + n, cap - n, spec, s);
            } else n += (size_t)snprintf(out + n, cap - n, spec, v);
        }
        if (n >= cap) n = cap - 1;
    }
    out[n] = 0;
}

void hle_OSReport(Cpu *c) {
    char buf[2048];
    guest_format(c, buf, sizeof buf, 3);
    fputs(buf, stdout);
}

void hle_RealMode(Cpu *c) { (void)c; }

void hle_OSPanic(Cpu *c) {
    char buf[2048], file[256];
    guest_format(c, buf, sizeof buf, 5);
    u32 i = 0;
    for (u32 ch; i < 255 && (ch = rd8(c->r[3] + i)); i++) file[i] = (char)ch;
    file[i] = 0;
    printf("[game halted: %s in %s line %u]\n", buf, file, c->r[4]);
    backtrace_guest(c);
    fflush(stdout);
    exit(5);
}
