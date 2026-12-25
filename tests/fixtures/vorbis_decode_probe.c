/* FMOD's own Vorbis decoder on a real stream, with the lifted bodies and with android/host/vorbis_decode.h, call by call.
 * argv: IMAGE STREAM CONTROL_WORD SEED LOOPS. SEED 0 plays the stream as it is, any other damages packets (page sums are made right again).
 * Built and run by tests/test_vorbis_decode.py. */
#define _GNU_SOURCE
#include <sched.h>
#include "host.h"
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <linux/perf_event.h>
#include <sys/ioctl.h>
#include <sys/syscall.h>
#include "vorbis_probe_table.h"          /* VP_FUNCTIONS(X), VP_IMPORTS(X) */

VOID_HIDDEN uint32_t g_eax, g_ecx, g_edx, g_esp, g_ebx, g_esi, g_edi, g_ebp;
VOID_HIDDEN double g_st_win[RECOMP_X87_SLOTS];
VOID_HIDDEN int64_t g_st_i64_win[RECOMP_X87_SLOTS];
VOID_HIDDEN int g_fp_sp = RECOMP_X87_SLOTS / 2, g_fp_top;
VOID_HIDDEN uint16_t g_fpu_cw = 0x027F;
uint16_t g_fpu_sw, g_fpu_tw = 0xffff;
unsigned g_fpu_top_bias;
VOID_HIDDEN uint64_t g_fp_round_mask = ~0ull, g_fp_store_mask = ~0ull;
VOID_HIDDEN uint16_t g_seg_cs, g_seg_ds, g_seg_es, g_seg_fs, g_seg_gs, g_seg_ss;
VOID_HIDDEN uint64_t g_mm[8];
VOID_HIDDEN xmm_t g_xmm[8];
VOID_HIDDEN uint32_t g_mxcsr = 0x1F80, g_fs_base, g_gs_base, g_es_base, g_cur_func;
VOID_HIDDEN ptrdiff_t g_mem_base = (ptrdiff_t)VOID_GUEST_BASE;
VOID_HIDDEN uint32_t g_icall_trace[ICALL_TRACE_SIZE], g_icall_from[ICALL_TRACE_SIZE], g_icall_trace_idx, g_icall_count;
VOID_HIDDEN uint32_t g_flag_k, g_flag_a, g_flag_b, g_flag_cf, g_backedges;
VOID_HIDDEN int void_fpu_cmp = 1;
VOID_HIDDEN void (*recomp_yield_hook)(void);
VOID_HIDDEN uint32_t g_enter_trace[1024], g_enter_idx;

enum { STATE = 0x20000000, STATE_BYTES = 0x10000, FILE_AT = STATE + 0x8000, HEAP = 0x21000000, HEAP_BYTES = 0x800000, STACK_LOW = 0x22000000, STACK_TOP = 0x22100000,
       IMPORT = 0x7FF00000, PCM = STATE + 0xA000, PCM_BYTES = 4096, CALLBACK = 0x7FE00000, MOST = 400000 };

static char folder[600];
const char *void_data_dir(void) { return folder; }
void void_log(const char *format, ...) { va_list a; va_start(a, format); vprintf(format, a); va_end(a); putchar('\n'); }
void void_lift_trap(uint32_t va, const char *why) { printf("TRAP %08X %s esp=%08X\n", va, why, g_esp); fflush(stdout); _exit(9); }
void void_cpuid(uint32_t leaf, uint32_t subleaf) { (void)leaf; (void)subleaf; g_eax = g_ebx = g_ecx = g_edx = 0; }

/* ---- the stream, FMOD's file callbacks and allocator */
static uint8_t *stream; static size_t stream_bytes, stream_at;
static uint32_t heap_at, heap_free[64];
#define ARG(i) MEM32(g_esp + 4u + 4u * (uint32_t)(i))
static void result(uint32_t eax) { g_eax = eax; g_esp += 4; }
static void file_read(void)
{
    size_t n = (size_t)ARG(1) * ARG(2), left = stream_bytes - stream_at;
    if (n > left) n = left;
    memcpy(GPTR(ARG(0)), stream + stream_at, n); stream_at += n; result((uint32_t)n);
}
static void file_seek(void)
{
    const int64_t by = (int64_t)(ARG(1) | (uint64_t)ARG(2) << 32), at = by + (ARG(3) == 1 ? (int64_t)stream_at : ARG(3) == 2 ? (int64_t)stream_bytes : 0);
    if (at < 0 || at > (int64_t)stream_bytes) { result(0xFFFFFFFFu); return; }
    stream_at = (size_t)at; result(0);
}
static void file_close(void) { result(0); }
static void file_tell(void) { result((uint32_t)stream_at); }
/* These three are stdcall. Sizes in powers of two with free lists: the same calls give the same addresses. */
static uint32_t heap_take(uint32_t bytes)
{
    const int k = 32 - __builtin_clz((bytes | 31u) + 16u);
    uint32_t at = heap_free[k];
    if (at) heap_free[k] = MEM32(at + 8); else { at = heap_at; heap_at += (1u << k) + 16u; if (heap_at > HEAP + HEAP_BYTES) void_lift_trap(bytes, "heap"); }
    MEM32(at) = (uint32_t)k; MEM32(at + 4) = bytes;
    return at + 16;
}
static void heap_give(uint32_t p) { const uint32_t at = p - 16, k = MEM32(at); MEM32(at + 8) = heap_free[k]; heap_free[k] = at; }
static void pool_take(void) { const uint32_t n = ARG(0); const uint32_t p = heap_take(n); memset(GPTR(p), 0xCD, n); result(p); g_esp += 4; }
static void pool_again(void)
{
    const uint32_t from = ARG(0), n = ARG(1), old = MEM32(from - 12), p = heap_take(n);
    memset(GPTR(p), 0xCD, n); memcpy(GPTR(p), GPTR(from), old < n ? old : n); heap_give(from); result(p); g_esp += 8;
}
static void pool_give(void) { heap_give(ARG(0)); result(0); g_esp += 4; }

/* ---- the C runtime names the decoder uses */
static double number(int i) { double v; memcpy(&v, GPTR(g_esp + 4u + 4u * (uint32_t)i), 8); return v; }
static void value(double v) { fp_push(v); g_esp += 4; }
static int order_with;                                                        /* qsort's guest comparison */
uint32_t void_call_guest(uint32_t va, int nargs, const uint32_t *args, int stdcall_pops);
static int order(const void *a, const void *b)
{
    const uint32_t args[2] = {(uint32_t)((uintptr_t)a - VOID_GUEST_BASE), (uint32_t)((uintptr_t)b - VOID_GUEST_BASE)};
    return (int)void_call_guest((uint32_t)order_with, 2, args, 0);
}
static void imported(const char *name)
{
    if (!strcmp(name, "_errno")) { result(STATE + 0x7F00); return; }
    if (!strcmp(name, "memset")) { memset(GPTR(ARG(0)), (int)ARG(1), ARG(2)); result(ARG(0)); return; }
    if (!strcmp(name, "memcpy") || !strcmp(name, "memmove")) { memmove(GPTR(ARG(0)), GPTR(ARG(1)), ARG(2)); result(ARG(0)); return; }
    if (!strcmp(name, "memcmp")) { result((uint32_t)memcmp(GPTR(ARG(0)), GPTR(ARG(1)), ARG(2))); return; }
    if (!strcmp(name, "memchr")) {
        const uint8_t *from = GPTR(ARG(0)), *at = memchr(from, (int)ARG(1), ARG(2));
        result(at ? ARG(0) + (uint32_t)(at - from) : 0); return;
    }
    if (!strcmp(name, "strlen")) { result((uint32_t)strlen(GPTR(ARG(0)))); return; }
    if (!strcmp(name, "abs")) { const int32_t v = (int32_t)ARG(0); result((uint32_t)(v < 0 ? -v : v)); return; }
    if (!strcmp(name, "qsort")) {
        order_with = (int)ARG(3);
        /* a merge sort by hand would be needed for equal keys; the codebooks' keys differ */
        qsort(GPTR(ARG(0)), ARG(1), ARG(2), order); result(0); return;
    }
    if (!strcmp(name, "floor")) { value(floor(number(0))); return; }
    if (!strcmp(name, "ldexp")) { value(ldexp(number(0), (int)ARG(2))); return; }
    if (!strcmp(name, "pow")) { value(pow(number(0), number(2))); return; }
    if (!strcmp(name, "_CIpow")) { const double b = fp_pop(), a = fp_pop(); value(pow(a, b)); return; }
    if (!strcmp(name, "sin")) { value(sin(number(0))); return; }
    if (!strcmp(name, "cos")) { value(cos(number(0))); return; }
    if (!strcmp(name, "atan")) { value(atan(number(0))); return; }
    if (!strcmp(name, "sqrt")) { value(sqrt(number(0))); return; }
    if (!strcmp(name, "log")) { value(log(number(0))); return; }
    if (!strcmp(name, "fabs")) { value(fabs(number(0))); return; }
    if (!strcmp(name, "_ftol")) { const double v = fp_pop(); const int64_t i = (int64_t)v; g_eax = (uint32_t)i; g_edx = (uint32_t)((uint64_t)i >> 32); g_esp += 4; return; }
    void_lift_trap(MEM32(g_esp), name);
}
#define X(address, name) static void import_##address(void) { imported(name); }
VP_IMPORTS(X)
#undef X
#define X(address, body) void body(void);
VP_FUNCTIONS(X)
#undef X
static const struct { uint32_t va; recomp_func_t fn; } functions[] = {
#define X(address, body) {0x##address##u, body},
    VP_FUNCTIONS(X)
#undef X
};
static recomp_func_t callbacks[] = {file_read, file_seek, file_close, file_tell, pool_take, pool_again, pool_give};
static const struct { uint32_t slot; recomp_func_t fn; } imports[] = {
#define X(address, name) {0x##address##u, import_##address},
    VP_IMPORTS(X)
#undef X
};
recomp_func_t void_resolve(uint32_t va)
{
    if (va >= CALLBACK && va < CALLBACK + sizeof callbacks / sizeof *callbacks) return callbacks[va - CALLBACK];
    if (va >= IMPORT && va < IMPORT + sizeof imports / sizeof *imports) return imports[va - IMPORT].fn;
    static struct { uint32_t va; recomp_func_t fn; } seen[4096];
    const uint32_t k = (va ^ va >> 12) & 4095;
    if (seen[k].va == va) return seen[k].fn;
    size_t lo = 0, hi = sizeof functions / sizeof *functions;
    while (lo < hi) { const size_t mid = (lo + hi) / 2; if (functions[mid].va < va) lo = mid + 1; else hi = mid; }
    if (lo == sizeof functions / sizeof *functions || functions[lo].va != va) void_lift_trap(va, "no function");
    seen[k].va = va; seen[k].fn = functions[lo].fn;
    return functions[lo].fn;
}
uint32_t void_call_guest(uint32_t va, int nargs, const uint32_t *args, int stdcall_pops)      /* as android/host/threads.c */
{
    recomp_func_t fn = void_resolve(va);
    const uint32_t entry = g_esp, ebx = g_ebx, esi = g_esi, edi = g_edi, ebp = g_ebp;
    for (int i = nargs; i > 0; --i) PUSH32(g_esp, args[i - 1]);
    PUSH32(g_esp, RECOMP_RETADDR);
    fn();
    if (g_esp != (stdcall_pops ? entry : entry - 4u * (uint32_t)nargs)) void_lift_trap(va, "stack");
    g_esp = entry; g_ebx = ebx; g_esi = esi; g_edi = edi; g_ebp = ebp;
    return g_eax;
}

/* ---- damage: bytes of packets change, the pages' sums follow */
static uint32_t sums[256];
static void damage(uint32_t seed)
{
    for (uint32_t i = 0; i < 256; ++i) { uint32_t r = i << 24; for (int k = 0; k < 8; ++k) r = r & 0x80000000u ? r << 1 ^ 0x04C11DB7u : r << 1; sums[i] = r; }
    uint64_t rng = seed * UINT64_C(0x9E3779B97F4A7C15) + 1;
    unsigned page = 0;
    for (size_t at = 0; at + 27 <= stream_bytes && !memcmp(stream + at, "OggS", 4); ++page) {
        const size_t segments = stream[at + 26], body = at + 27 + segments;
        size_t bytes = 0;
        for (size_t i = 0; i < segments; ++i) bytes += stream[at + 27 + i];
        if (body + bytes > stream_bytes) break;
        if (page >= 3) for (size_t i = 0; i < bytes; ++i) {               /* pages 0..2 hold the headers */
            rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17;
            if (!((rng >> 20) % 211)) stream[body + i] ^= (uint8_t)(1u << (rng >> 50 & 7));
        }
        uint32_t sum = 0;
        memset(stream + at + 22, 0, 4);
        for (size_t i = at; i < body + bytes; ++i) sum = sum << 8 ^ sums[sum >> 24 ^ stream[i]];
        memcpy(stream + at + 22, &sum, 4);
        at = body + bytes;
    }
}

/* ---- one pass over the stream */
typedef struct row { uint32_t eax, esp, kept, section, heap_at; uint64_t memory, pcm; } row;
typedef struct side { uint32_t count, open, channels, rate, instructions_ok; uint64_t instructions; int16_t samples[]; } side;
static uint64_t digest(const void *data, size_t bytes)
{
    const uint8_t *p = data; uint64_t h = UINT64_C(0xCBF29CE484222325), v;
    for (; bytes >= 8; bytes -= 8, p += 8) { memcpy(&v, p, 8); h = (h ^ v) * UINT64_C(0x100000001B3); h ^= h >> 29; }
    while (bytes--) h = (h ^ *p++) * UINT64_C(0x100000001B3);
    return h;
}
static int counter(void)
{
    struct perf_event_attr a = {.type = PERF_TYPE_HARDWARE, .size = sizeof a, .config = PERF_COUNT_HW_INSTRUCTIONS, .exclude_kernel = 1, .exclude_hv = 1, .disabled = 1};
    return (int)syscall(__NR_perf_event_open, &a, 0, -1, -1, 0);
}
static void play(side *out, row *rows, const char *image, uint16_t cw, int check, int loops)
{
    int fd = open(image, O_RDONLY); struct stat st;
    if (fd < 0 || fstat(fd, &st) || read(fd, GPTR(FMOD_BASE), (size_t)st.st_size) != st.st_size) void_lift_trap(0, "image");
    close(fd);
#define X(address, name) MEM32(0x##address##u) = 0;
    VP_IMPORTS(X)
#undef X
    for (uint32_t i = 0; i < sizeof imports / sizeof *imports; ++i) MEM32(imports[i].slot) = IMPORT + i;
    MEM32(0x110472D0) = STATE;                                             /* FMOD's state; its default pool calls back */
    MEM32(STATE + 0x29BC + 0x30) = CALLBACK + 4; MEM32(STATE + 0x29BC + 0x34) = CALLBACK + 5; MEM32(STATE + 0x29BC + 0x38) = CALLBACK + 6;
    g_fpu_cw = cw; fp_cw_masks(cw);
    g_esp = STACK_TOP - 64;
    void_call_guest(0x11034B98, 0, NULL, 0);                               /* FMOD's start-up fills the window tables */
    const int event = check ? -1 : counter();
    if (event >= 0) { ioctl(event, PERF_EVENT_IOC_RESET, 0); ioctl(event, PERF_EVENT_IOC_ENABLE, 0); }
    size_t samples = 0;
    for (int loop = 0; loop < loops; ++loop) {
        heap_at = HEAP; memset(heap_free, 0, sizeof heap_free); stream_at = 0;
        g_esp = STACK_TOP - 64; g_ebx = 0xB0B0B0B0u; g_esi = 0x51515151u; g_edi = 0xD1D1D1D1u; g_ebp = 0xBBBBBBBBu;
        const uint32_t with[8] = {FILE_AT, FILE_AT + 64, 0, 0, CALLBACK, CALLBACK + 1, CALLBACK + 2, CALLBACK + 3};
        out->open = void_call_guest(0x11034E25, 8, with, 0);
        if (out->open) return;
        const uint32_t whose[2] = {FILE_AT + 64, 0xFFFFFFFFu}, info = void_call_guest(0x110366A9, 2, whose, 0);
        out->channels = MEM32(info + 4); out->rate = MEM32(info + 8);
        uint32_t errors = 0;
        for (uint32_t i = 0; i < MOST; ++i) {
            /* lengths FMOD would use and odd ones */
            const uint32_t length = check ? (i % 7 == 3 ? 6u : i % 5 == 4 ? 1000u : (uint32_t)PCM_BYTES) : (uint32_t)PCM_BYTES;
            const uint32_t args[7] = {FILE_AT + 64, PCM, length, 0, 2, 1, i % 3 ? STATE + 0x7F10 : 0};
            uint32_t entry = g_esp;
            for (int k = 7; k > 0; --k) PUSH32(g_esp, args[k - 1]);
            PUSH32(g_esp, RECOMP_RETADDR);
            void_resolve(0x11036705)();
            const uint32_t got = g_eax;
            if (check) {
                row *r = rows + i;
                r->eax = got; r->esp = g_esp; r->kept = g_ebx ^ g_esi * 3u ^ g_edi * 5u ^ g_ebp * 7u; r->section = MEM32(STATE + 0x7F10); r->heap_at = heap_at;
                r->memory = digest(GPTR(STATE), STATE_BYTES) ^ digest(GPTR(HEAP), heap_at - HEAP) * 3u ^ digest(GPTR(FMOD_BASE), 0x90000) * 5u;
                r->pcm = digest(GPTR(PCM), PCM_BYTES);
                if ((int32_t)got > 0 && samples + got / 2 <= MOST * 32ul) { memcpy(out->samples + samples, GPTR(PCM), got); samples += got / 2; }
            }
            out->count = i + 1;
            g_esp = entry;
            if (!got || ((int32_t)got < 0 && ++errors > 200)) break;
        }
        if (g_fp_top) void_lift_trap(0, "x87 stack");
    }
    if (event >= 0) { ioctl(event, PERF_EVENT_IOC_DISABLE, 0); uint64_t n; if (read(event, &n, 8) == 8) { out->instructions = n; out->instructions_ok = 1; } }
}

int main(int argc, char **argv)
{
    if (argc != 6) return 2;
    cpu_set_t little; CPU_ZERO(&little); CPU_SET(0, &little); CPU_SET(1, &little);
    sched_setaffinity(0, sizeof little, &little);                          /* the fast cores may be measuring something else */
    int fd = open(argv[2], O_RDONLY); struct stat st;
    if (fd < 0 || fstat(fd, &st)) { perror("stream"); return 2; }
    stream_bytes = (size_t)st.st_size; stream = malloc(stream_bytes);
    if (read(fd, stream, stream_bytes) != st.st_size) return 2;
    close(fd);
    const uint16_t cw = (uint16_t)strtoul(argv[3], NULL, 16); const uint32_t seed = (uint32_t)strtoul(argv[4], NULL, 0); const int loops = atoi(argv[5]);
    if (seed) damage(seed);
    if (mmap((void *)(uintptr_t)VOID_GUEST_BASE, (size_t)1 << 32, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED, -1, 0) == MAP_FAILED) { perror("guest"); return 2; }
    const size_t each = sizeof(side) + MOST * 64ul, all = MOST * sizeof(row);
    side *sides[2]; row *rows[2];
    char base[400]; snprintf(base, sizeof base, "%s", argv[0]); *strrchr(base, '/') = 0;
    for (int s = 0; s < 2; ++s) {
        sides[s] = mmap(NULL, each, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
        rows[s] = mmap(NULL, all, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
        if (sides[s] == MAP_FAILED || rows[s] == MAP_FAILED) return 2;
        snprintf(folder, sizeof folder, "%s/%s", base, s ? "native" : "lifted"); mkdir(folder, 0700);
        char marker[700]; snprintf(marker, sizeof marker, "%s/vorbis_decode_off", folder);
        if (!s) close(open(marker, O_CREAT | O_WRONLY, 0600));
        fflush(stdout);
        const pid_t child = fork();
        if (!child) { play(sides[s], rows[s], argv[1], cw, !loops, loops ? loops : 1); fflush(stdout); _exit(0); }
        int status; waitpid(child, &status, 0);
        if (status) { printf("FAIL side %d ended with %x after %u calls\n", s, status, sides[s]->count); return 1; }
    }
    const side *a = sides[0], *b = sides[1];
    if (a->open || b->open) { printf("FAIL open %d %d\n", (int)a->open, (int)b->open); return 1; }
    if (loops) {
        printf("COST %s: %u calls, %u channels, lifted %.1f native %.1f Mi (%s)\n", strrchr(argv[2], '/') + 1, a->count, a->channels, a->instructions / 1048576.0, b->instructions / 1048576.0,
               a->instructions_ok && b->instructions_ok ? "counted" : "no counter");
        return 0;
    }
    if (a->count != b->count) { printf("FAIL calls %u %u\n", a->count, b->count); return 1; }
    const int exact = !(cw & 0x0C00);
    uint32_t bad = 0, touched = 0; size_t samples = 0, apart = 0; int most = 0, peak = 0; uint32_t negative = 0;
    for (uint32_t i = 0; i < a->count; ++i) {
        const row *x = rows[0] + i, *y = rows[1] + i;
        touched += x->memory != y->memory;
        if (x->eax != y->eax || x->esp != y->esp || x->kept != y->kept || x->section != y->section || x->heap_at != y->heap_at || (exact && (x->memory != y->memory || x->pcm != y->pcm))) {
            if (bad++ < 5) printf("FAIL call %u: eax %d %d esp %08X %08X kept %d section %d heap %d memory %d pcm %d\n", i, (int)x->eax, (int)y->eax, x->esp, y->esp,
                                  x->kept == y->kept, x->section == y->section, x->heap_at == y->heap_at, x->memory == y->memory, x->pcm == y->pcm);
        }
        if ((int32_t)x->eax > 0) samples += x->eax / 2; else negative += (int32_t)x->eax < 0;
    }
    if (samples > MOST * 32ul) samples = MOST * 32ul;
    for (size_t i = 0; i < samples; ++i) { const int d = abs(a->samples[i] - b->samples[i]); apart += d != 0; if (d > most) most = d; if (abs(a->samples[i]) > peak) peak = abs(a->samples[i]); }
    if (bad) return 1;
    if (peak < 256) { printf("FAIL silence: %zu samples, peak %d\n", samples, peak); return 1; }
    printf("PASS cw %04X seed %u: %u calls, %zu samples (peak %d), %u channels at %u Hz, %u holes, %zu samples differ, by %d at most, floats in %u calls\n", cw, seed, a->count, samples, peak, a->channels, a->rate, negative, apart, most, touched);
    return exact ? 0 : most > 1;
}
