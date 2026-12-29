/* Loads Luigi's Mansion (main.dol) and runs it from its entry point. */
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
static DiscFile files[2048];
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
void disc_read_bytes(u64 a, u32 len, u8 *dst) {
    static int cached_idx = -1, cached_fd = -1;
    memset(dst, 0, len);
    if (cached_idx >= 0) {
        DiscFile *f = &files[cached_idx];
        if (a >= (u64)f->off && a + len <= (u64)f->off + f->size) {
            if (pread(cached_fd, dst, len, (off_t)(a - f->off)) != (ssize_t)len)
                fprintf(stderr, "short stream read %s\n", f->path);
            return;
        }
    }
    for (int i = 0; i < nfiles; i++) {
        DiscFile *f = &files[i];
        if (a >= (u64)f->off + f->size || a + len <= f->off) continue;
        if (cached_idx != i) {
            if (cached_fd >= 0) { close(cached_fd); cached_fd = -1; cached_idx = -1; }
            char p[900]; snprintf(p, sizeof p, "%s/files%s", root, f->path);
            cached_fd = open(p, O_RDONLY);
            if (cached_fd < 0) { fprintf(stderr, "missing %s\n", p); return; }
            cached_idx = i;
        }
        u64 s = a > f->off ? a - f->off : 0, d = f->off > a ? f->off - a : 0;
        u64 n = f->size - s; if (n > len - d) n = len - d;
        if (pread(cached_fd, dst + d, n, (off_t)s) != (ssize_t)n)
            fprintf(stderr, "short stream read %s\n", f->path);
    }
}

static void map_memory(void) {
    if (mmap(g_mem, 1ull << 32, PROT_NONE, MAP_PRIVATE | MAP_ANON | MAP_NORESERVE, -1, 0) != g_mem) { fprintf(stderr, "the memory for the game is taken\n"); exit(1); }
#ifdef __ANDROID__
    int fd = memfd_create("ram", 0);
#else
    char name[] = "/tmp/lmramXXXXXX";
    int fd = mkstemp(name);
    unlink(name);
#endif
    if (fd < 0 || ftruncate(fd, RAM_SIZE)) exit(1);
    u32 views[] = { 0, 0x80000000u, 0xc0000000u };
    for (int i = 0; i < 3; i++) if (mmap(g_mem + views[i], RAM_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, fd, 0) == MAP_FAILED) { perror("mmap"); exit(1); }
    mmap(g_mem + 0xe0000000u, 0x4000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON | MAP_FIXED, -1, 0);
}

static u32 load_dol(const char *path) {
    u32 size; u8 *d = slurp(path, &size);
    u32 bss_addr = be(d + 0xd8), bss_size = be(d + 0xdc), entry = be(d + 0xe0);
    if (bss_size) memset(g_mem + bss_addr, 0, bss_size);
    for (int i = 0; i < 18; i++) {
        u32 off = be(d + 4 * i);
        u32 addr = be(d + 0x48 + 4 * i);
        u32 sz = be(d + 0x90 + 4 * i);
        if (!sz) continue;
        memcpy(g_mem + addr, d + off, sz);
    }
    free(d);
    return entry;
}

static void crash(int sig, siginfo_t *si, void *u) {
    (void)u;
    fprintf(stderr, "host signal %d at guest address %llx\n", sig, (unsigned long long)((u8 *)si->si_addr - g_mem));
    if (cpu.r[3] >= 0x80000000u && cpu.r[3] < 0x817fff00u) {
        fprintf(stderr, "  [r3=%08x]: %08x %08x %08x %08x\n", cpu.r[3], rd32(cpu.r[3]), rd32(cpu.r[3]+4), rd32(cpu.r[3]+8), rd32(cpu.r[3]+12));
    }
    if (cpu.r[13] >= 0x80000000u && cpu.r[13] < 0x817fe000u) {
        u32 mgr = rd32(cpu.r[13] + 2008);
        fprintf(stderr, "  [r13+2008=%08x]", mgr);
        if (mgr >= 0x80000000u && mgr < 0x817fff00u) fprintf(stderr, ": %08x %08x %08x %08x", rd32(mgr), rd32(mgr+4), rd32(mgr+8), rd32(mgr+12));
        fprintf(stderr, "\n");
    }
#ifndef __ANDROID__
    void *bt[16]; int bn = backtrace(bt, 16); backtrace_symbols_fd(bt, bn, 2);
#endif
    backtrace_guest(&cpu);
    fflush(stdout);
    _exit(4);
}

static void dump_usr1(int sig) {
    (void)sig;
    extern void os_dump_fibers(void);
    os_dump_fibers();
    fflush(stderr);
    if (getenv("LM_DUMP_EXIT")) _exit(0);
}

int game_run(const char *dir) {
    signal(SIGUSR1, dump_usr1);
    signal(SIGALRM, dump_usr1);
    if (getenv("LM_DUMP_AFTER")) alarm((unsigned)atoi(getenv("LM_DUMP_AFTER")));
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
    snprintf(p, sizeof p, "%s/sys/main.dol", dir);
    u32 entry = load_dol(p);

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
#ifdef WATCH_WRITES
    if (getenv("NF_WATCH_EARLY")) { extern u32 g_watch_write; g_watch_write = (u32)strtoul(getenv("NF_WATCH_EARLY"), 0, 16); }
#endif
    printf("[booting Super Monkey Ball main.dol at %08x]\n", entry);
    guest_call(&cpu, entry);
    printf("[program returned]\n");
    return 0;
}
