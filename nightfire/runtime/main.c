/* Loads the shooter program and runs it from its entry point. */
#include "host.h"
#include "render.h"
#include "vr.h"
#include <fcntl.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#ifndef __ANDROID__
#include <execinfo.h>
#endif

#define RAM_SIZE (24u << 20)
static Cpu cpu;

typedef struct { u32 off, size; char path[256]; } DiscFile;
static DiscFile files[1024];
static int nfiles;
static char root[512];
static u8 *fst; static u32 fst_size;

static u8 *slurp(const char *path, u32 *size) {
    FILE *f = fopen(path, "rb");
    if (!f) { fprintf(stderr, "cannot open %s\n", path); exit(1); }
    fseek(f, 0, SEEK_END); *size = (u32)ftell(f); rewind(f);
    u8 *b = malloc(*size);
    if (fread(b, 1, *size, f) != *size) exit(1);
    fclose(f);
    return b;
}
static u32 be(const u8 *p) { return (u32)p[0] << 24 | (u32)p[1] << 16 | (u32)p[2] << 8 | p[3]; }

static u32 walk(u32 i, u32 end, const char *dir) {
    const char *names = (const char *)fst + be(fst + 8) * 12;
    while (i < end) {
        const u8 *e = fst + 12 * i;
        char p[256];
        snprintf(p, sizeof p, "%s/%s", dir, names + (be(e) & 0xffffff));
        if (e[0]) i = walk(i + 1, be(e + 8), p);
        else { DiscFile *f = &files[nfiles++]; f->off = be(e + 4); f->size = be(e + 8); strcpy(f->path, p); i++; }
    }
    return end;
}
void disc_open(const char *dir) {
    char p[600];
    snprintf(root, sizeof root, "%s", dir);
    snprintf(p, sizeof p, "%s/sys/fst.bin", dir);
    fst = slurp(p, &fst_size);
    walk(1, be(fst + 8), "");
}
void disc_read(u32 off, u32 len, u8 *dst) {
    u64 a = (u64)off << 2;
    memset(dst, 0, len);
    for (int i = 0; i < nfiles; i++) {
        DiscFile *f = &files[i];
        if (a >= (u64)f->off + f->size || a + len <= f->off) continue;
        char p[900]; snprintf(p, sizeof p, "%s/files%s", root, f->path);
        int fd = open(p, O_RDONLY);
        if (fd < 0) { fprintf(stderr, "missing %s\n", p); exit(1); }
        u64 s = a > f->off ? a - f->off : 0, d = f->off > a ? f->off - a : 0;
        u64 n = f->size - s; if (n > len - d) n = len - d;
        if (pread(fd, dst + d, n, (off_t)s) != (ssize_t)n) fprintf(stderr, "short read %s\n", p);
        close(fd);
        if (g_verbose) printf("[read %s +%llx %llx]\n", f->path, (unsigned long long)s, (unsigned long long)n);
    }
}

static void map_memory(void) {
    if (mmap(g_mem, 1ull << 32, PROT_NONE, MAP_PRIVATE | MAP_ANON | MAP_NORESERVE, -1, 0) != g_mem) { fprintf(stderr, "the memory for the game is taken\n"); exit(1); }
#ifdef __ANDROID__
    int fd = memfd_create("ram", 0);
#else
    char name[] = "/tmp/nframXXXXXX";
    int fd = mkstemp(name);
    unlink(name);
#endif
    if (fd < 0 || ftruncate(fd, RAM_SIZE)) exit(1);
    u32 views[] = { 0, 0x80000000u, 0xc0000000u };
    for (int i = 0; i < 3; i++) if (mmap(g_mem + views[i], RAM_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, fd, 0) == MAP_FAILED) { perror("mmap"); exit(1); }
    mmap(g_mem + 0xe0000000u, 0x4000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON | MAP_FIXED, -1, 0);
}

static void load_elf(const char *path) {
    u32 size; u8 *e = slurp(path, &size);
    u32 ph = be(e + 28), n = (u32)e[44] << 8 | e[45];
    for (u32 i = 0; i < n; i++) {
        const u8 *p = e + ph + 32 * i;
        if (be(p) != 1) continue;
        memcpy(g_mem + be(p + 8), e + be(p + 4), be(p + 16));
    }
    free(e);
}

/* The game's programs pass state to each other in 4 KB at 0x80003100, then replace themselves in memory.
   Both Nightfire.elf (shooter) and driving.elf (driving/rail-shooter) are recompiled and share the runtime. */
#define HANDOFF 0x80003100u
#define HANDOFF_SIZE 0x1000u
static const char *handoff_path(void) { const char *p = getenv("NF_HANDOFF_FILE"); return p ? p : "/tmp/nf_handoff.bin"; }
void hle_RunElf(Cpu *c) {
    (void)c;
    char target[64], low[64];
    int i = 0;
    for (; i < 63; i++) {
        u8 ch = g_mem[HANDOFF + 1204 + i];
        if (!ch) break;
        target[i] = (char)ch;
        low[i] = (ch >= 'A' && ch <= 'Z') ? (char)(ch + 32) : (char)ch;
    }
    target[i] = low[i] = 0;
    int next_driving = strstr(low, "driving") ? 1 : strstr(low, "nightfire") ? 0 : !g_driving;
    u8 tag[4] = { 'N', 'F', 'E', (u8)('0' + next_driving) };
    FILE *f = fopen(handoff_path(), "wb");
    if (!f || fwrite(g_mem + HANDOFF, 1, HANDOFF_SIZE, f) != HANDOFF_SIZE || fwrite(tag, 1, 4, f) != 4) { perror(handoff_path()); exit(1); }
    fclose(f);
    printf("[program launch: target='%s' (driving=%d) level %08x sublevel %u]\n", target, next_driving, rd32(HANDOFF + 332), rd32(HANDOFF + 324));
    fflush(stdout);
    platform_restart();
}
void hle_LaunchDriving(Cpu *c) {
    u32 src = c->r[3], len = c->r[4];
    if (len > HANDOFF_SIZE) len = HANDOFF_SIZE;
    wr32(src + 2428, 1);
    wr32(src + 2412, rd32(c->r[13] - 31348) != 0);
    memcpy(g_mem + HANDOFF, g_mem + src, len);
    hle_RunElf(c);
}
static void load_handoff(void) {
    const char *e = getenv("NF_ELF");
    if (e && !strcmp(e, "driving")) g_driving = 1;
    if (!getenv("NF_HANDOFF")) return;
    u32 n; u8 *b = slurp(handoff_path(), &n);
    if (n >= HANDOFF_SIZE) memcpy(g_mem + HANDOFF, b, HANDOFF_SIZE);
    if (n >= HANDOFF_SIZE + 4 && b[HANDOFF_SIZE] == 'N' && b[HANDOFF_SIZE + 1] == 'F' && b[HANDOFF_SIZE + 2] == 'E')
        g_driving = (b[HANDOFF_SIZE + 3] == '1');
    remove(handoff_path());
    free(b);
}

static void crash(int sig, siginfo_t *si, void *u) {
    (void)u;
    fprintf(stderr, "host signal %d at guest address %llx\n", sig, (unsigned long long)((u8 *)si->si_addr - g_mem));
#ifndef __ANDROID__
    void *bt[16]; int bn = backtrace(bt, 16); backtrace_symbols_fd(bt, bn, 2);
#endif
    backtrace_guest(&cpu);
    fflush(stdout);
    _exit(4);
}

int game_run(const char *dir) {
    char p[600];
    g_verbose = getenv("NF_VERBOSE") ? atoi(getenv("NF_VERBOSE")) : 0;
    setvbuf(stdout, 0, _IOLBF, 0);
    static u8 alt[1 << 16];
    stack_t ss = { .ss_sp = alt, .ss_size = sizeof alt };
    sigaltstack(&ss, 0);
    struct sigaction sa = { .sa_sigaction = crash, .sa_flags = SA_SIGINFO | SA_ONSTACK };
    sigaction(SIGSEGV, &sa, 0); sigaction(SIGBUS, &sa, 0);
    map_memory();
    disc_open(dir);
    load_handoff();
    os_select_elf(g_driving);
    snprintf(p, sizeof p, "%s/files/%s", dir, g_driving ? "driving.elf" : "Nightfire.elf");
    if (g_driving) printf("[booting driving.elf]\n");
    load_elf(p);

    u32 n; snprintf(p, sizeof p, "%s/sys/boot.bin", dir);
    u8 *boot = slurp(p, &n); memcpy(g_mem + 0x80000000u, boot, 32);
    snprintf(p, sizeof p, "%s/sys/bi2.bin", dir);
    u8 *bi2 = slurp(p, &n);
    u32 fst_at = (0x81800000u - fst_size) & ~31u, bi2_at = fst_at - 0x2000;
    memcpy(g_mem + fst_at, fst, fst_size);
    memcpy(g_mem + bi2_at, bi2, 0x2000);
    wr32(0x80000020, 0x0d15ea5e); wr32(0x80000024, 1); wr32(0x80000028, RAM_SIZE); wr32(0x8000002c, 1);
    wr32(0x80000030, 0); wr32(0x80000034, bi2_at);
    wr32(0x80000038, fst_at); wr32(0x8000003c, fst_size);
    wr32(0x800000f0, RAM_SIZE); wr32(0x800000f4, bi2_at);
    wr32(0x800000f8, 162000000); wr32(0x800000fc, 486000000);

    g_cpu = &cpu;
    hw_init();
    vr_init();
    platform_init();
    render_init();
    cpu.msr = 0x2030;
    guest_call(&cpu, 0x80007100);
    printf("[program returned]\n");
    return 0;
}
