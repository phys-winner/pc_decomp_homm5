/* The terrain's checksum inside one full snapshot of the undo journal (1.6 and 2.1).
 *
 * The first commit on a map snapshots every object of the world (0050C4A0; 1.6 00A563C0, 2.1
 * 004DC450) and takes a checksum of each through CWorldCRCSaver. The destructor of that stream
 * (1.6 004A6550) serializes every object the first one refers to. In 1.6 and 2.1 most of them
 * refer to NVisit::CCTerrainInfo, so its serializer (1.6 004B0790, 2.1 004E2300) sums the same
 * megabyte of terrain thousands of times in one call: 3.2 s of 3.9 s in 1.6, 0.6 s of 0.75 s in
 * 2.1 on a Mali-T830 phone. Tribes of the East does not do this.
 *
 * The stream's begin-chunk is `mov al,1; ret 8`, its end-chunk `ret`, "reading" is false, and
 * its writer only runs adler32 over the chunk's number and its bytes, so a pass over unchanged
 * terrain is one fixed map of the running sum (a, b): a' = a + A, b' = b + L*a + B (mod 65521),
 * L being the length. The original makes the first passes; two of them with different a give A, L
 * and B, a third must confirm them. After that the map is applied instead of the pass. At the end
 * of the snapshot the original makes one more pass over a stream of our own: if the map no longer
 * holds, the whole snapshot is taken again by the original.
 *
 * Nothing is kept beyond one 0050C4A0 on its thread. A pass is the original's when the stream is
 * not CWorldCRCSaver, when the terrain's header or a layer's record differs from the passes that
 * were measured, and when a measured pass did anything but change the sums.
 *
 * Markers in the data folder (a file that holds 1): snapshot-terrain-original, the original only;
 * snapshot-terrain-verify, each full snapshot is taken a second time by the original, every pass
 * and every entry (state, checksum, flag, sum) is compared, and the log has the result. */
#include "host.h"

#ifdef HOMM5_LEGACY_UI
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "native_mode.h"

/* Manual, verified edition selection (as in zlib_writer_native.c); there is no ToE counterpart. */
#ifdef HOMM5_EDITION
#define TERRAIN_HOF (HOMM5_EDITION[0] == 'h')
#else
#define TERRAIN_HOF 0
#endif
#define TERRAIN_SERIALIZE (TERRAIN_HOF ? 0x004E2300u : 0x004B0790u)
#define TERRAIN_CRC_SAVER (TERRAIN_HOF ? 0x00E0AF9Cu : 0x00DF2E0Cu)
#define TERRAIN_HEAD_BYTES (TERRAIN_HOF ? 0x88u : 0x78u)   /* +14h: sizes, layers, the arrays' descriptors */
enum { ADLER = 65521, STREAM_BYTES = 0x40, LAYER_LIMIT = 1 << 16, TERRAINS = 4, PASS_LIMIT = 64 };
enum { PASS_FIRST, PASS_SECOND, PASS_CONFIRM, PASS_KNOWN, PASS_ORIGINAL };

typedef struct { uint32_t a_in, b_in, a_add, b_diff, length, b_add; } sum_map;

typedef struct {
    int state;
    uint32_t self, mode[3];                 /* the terrain; stream +4..+Ch */
    int cells;                              /* the stream has one sum or two (+30h data, +34h strings) */
    sum_map sum[2];
    uint32_t flags[4];
    uint8_t head[0x88], layers[LAYER_LIMIT], stream[STREAM_BYTES];
    uint32_t layer_bytes;
    unsigned measured, applied;
} terrain_memo;

static void_fn terrain_original;
static _Thread_local struct { int active, verify; unsigned original, applied, differ; terrain_memo *memo; } T;

static uint32_t canonical(uint32_t sum) { return (sum & 0xFFFFu) < ADLER && sum >> 16 < ADLER; }

static uint32_t sum_apply(const sum_map *m, uint32_t sum)
{
    const uint32_t a = sum & 0xFFFFu, b = sum >> 16;
    return (uint32_t)((b + (uint64_t)m->length * a + m->b_add) % ADLER) << 16 | (a + m->a_add) % ADLER;
}

static uint32_t inverse(uint32_t v)         /* v^(p-2) mod p */
{
    uint64_t r = 1, x = v % ADLER;
    for (uint32_t e = ADLER - 2u; e; e >>= 1, x = x * x % ADLER) if (e & 1u) r = r * x % ADLER;
    return (uint32_t)r;
}

static uint32_t layers_of(uint32_t self, uint32_t *bytes)
{
    const uint32_t first = MEM32(self + 0x1Cu);
    *bytes = MEM32(self + 0x20u) - first;
    return first;
}

static int content_same(const terrain_memo *m)
{
    uint32_t bytes, first = layers_of(m->self, &bytes);
    return bytes == m->layer_bytes && !memcmp(GPTR(m->self + 0x14u), m->head, TERRAIN_HEAD_BYTES) &&
           (!bytes || !memcmp(GPTR(first), m->layers, bytes));
}

static int content_take(terrain_memo *m)
{
    uint32_t bytes, first = layers_of(m->self, &bytes);
    if (bytes > LAYER_LIMIT) return 0;
    m->layer_bytes = bytes;
    memcpy(m->head, GPTR(m->self + 0x14u), TERRAIN_HEAD_BYTES);
    if (bytes) memcpy(m->layers, GPTR(first), bytes);
    return 1;
}

static terrain_memo *memo_of(uint32_t self, uint32_t stream)
{
    for (int i = 0; T.memo && i < TERRAINS; ++i) {
        terrain_memo *m = &T.memo[i];
        if (!m->self) {
            m->self = self;
            memcpy(m->mode, GPTR(stream + 4u), sizeof m->mode);
        }
        if (m->self == self && !memcmp(m->mode, GPTR(stream + 4u), sizeof m->mode)) return m;
    }
    return NULL;
}

/* One pass by the original that also measures it: anything but new sums ends the measuring. */
static void pass_measured(terrain_memo *m, uint32_t stream)
{
    const uint32_t esp = g_esp, list = MEM32(stream + 0x10u);
    const uint32_t cell[2] = { MEM32(stream + 0x30u), MEM32(stream + 0x34u) };
    const uint32_t ends[2] = { MEM32(list), MEM32(list + 4u) };
    const int cells = cell[1] && cell[1] != cell[0] ? 2 : 1;
    uint32_t in[2] = { MEM32(cell[0]), cells == 2 ? MEM32(cell[1]) : 0 };
    uint8_t before[STREAM_BYTES];
    memcpy(before, GPTR(stream), sizeof before);
    terrain_original();
    const uint32_t out[2] = { MEM32(cell[0]), cells == 2 ? MEM32(cell[1]) : 0 };
    const uint32_t flags[4] = { g_flag_k, g_flag_a, g_flag_b, g_flag_cf };
    if (g_eax || g_ecx != stream || g_edx != TERRAIN_CRC_SAVER || g_esp != esp + 8u || MEM32(esp + 4u) != stream ||
        memcmp(before, GPTR(stream), sizeof before) || ends[0] != MEM32(list) || ends[1] != MEM32(list + 4u) ||
        !canonical(in[0]) || !canonical(in[1]) || !canonical(out[0]) || !canonical(out[1]) ||
        ++m->measured > PASS_LIMIT || (m->state != PASS_FIRST && (m->cells != cells || memcmp(m->flags, flags, sizeof flags)))) {
        m->state = PASS_ORIGINAL;
        return;
    }
    if (m->state != PASS_FIRST && !content_same(m)) m->state = PASS_FIRST;  /* a first pass resolves the layers' records */
    if (m->state == PASS_FIRST) {
        m->cells = cells;
        memcpy(m->flags, flags, sizeof flags);
        memcpy(m->stream, before, sizeof before);
        m->state = content_take(m) ? PASS_SECOND : PASS_ORIGINAL;
        for (int i = 0; i < cells; ++i) {
            sum_map *s = &m->sum[i];
            s->a_in = in[i] & 0xFFFFu; s->b_in = in[i] >> 16;
            s->a_add = ((out[i] & 0xFFFFu) + ADLER - s->a_in) % ADLER;
            s->b_diff = ((out[i] >> 16) + ADLER - s->b_in) % ADLER;
        }
        return;
    }
    if (m->state == PASS_SECOND) {
        for (int i = 0; i < cells; ++i) {
            sum_map *s = &m->sum[i];
            const uint32_t a = in[i] & 0xFFFFu, diff = ((out[i] >> 16) + ADLER - (in[i] >> 16)) % ADLER;
            if (a == s->a_in) {
                if (cells == 2 && i == 1 && in[i] == out[i] && !s->a_add && !s->b_diff) { s->length = s->b_add = 0; continue; }
                return;                     /* the same start says nothing new: wait for another one */
            }
            s->length = (uint32_t)((uint64_t)(diff + ADLER - s->b_diff) * inverse(a + ADLER - s->a_in) % ADLER);
            s->b_add = (uint32_t)((diff + (uint64_t)(ADLER - s->length) * a) % ADLER);
        }
        m->state = PASS_CONFIRM;
        for (int i = 0; i < cells; ++i) if (sum_apply(&m->sum[i], in[i]) != out[i]) m->state = PASS_ORIGINAL;
        return;
    }
    m->state = PASS_KNOWN;
    for (int i = 0; i < cells; ++i) if (sum_apply(&m->sum[i], in[i]) != out[i]) m->state = PASS_ORIGINAL;
}

static int pass_applies(const terrain_memo *m, uint32_t stream, uint32_t cell[2])
{
    cell[0] = MEM32(stream + 0x30u);
    cell[1] = MEM32(stream + 0x34u);
    return (cell[1] && cell[1] != cell[0] ? 2 : 1) == m->cells && canonical(MEM32(cell[0])) &&
           (m->cells == 1 || canonical(MEM32(cell[1]))) && content_same(m);
}

static void terrain_serialize(void)
{
    const uint32_t esp = g_esp, stream = MEM32(esp + 4u);
    if (!T.active || !stream || MEM32(stream) != TERRAIN_CRC_SAVER) { terrain_original(); return; }
    terrain_memo *m = memo_of(g_ecx, stream);
    uint32_t cell[2];
    if (!m || m->state == PASS_ORIGINAL || (m->state == PASS_KNOWN && !pass_applies(m, stream, cell))) {
        ++T.original;
        terrain_original();
        return;
    }
    if (m->state != PASS_KNOWN) { ++T.original; pass_measured(m, stream); return; }
    uint32_t sum[2] = { sum_apply(&m->sum[0], MEM32(cell[0])), m->cells == 2 ? sum_apply(&m->sum[1], MEM32(cell[1])) : 0 };
    ++m->applied;
    ++T.applied;
    if (T.verify) {                         /* the second snapshot: the original's pass against the map */
        terrain_original();
        if (MEM32(cell[0]) != sum[0] || (m->cells == 2 && MEM32(cell[1]) != sum[1]) || g_eax || g_ecx != stream ||
            g_edx != TERRAIN_CRC_SAVER || g_esp != esp + 8u || g_flag_k != m->flags[0] || g_flag_a != m->flags[1] ||
            g_flag_b != m->flags[2] || g_flag_cf != m->flags[3]) ++T.differ;
        return;
    }
    MEM32(cell[0]) = sum[0];
    if (m->cells == 2) MEM32(cell[1]) = sum[1];
    g_eax = 0;                              /* xor eax,eax; ret 4 */
    g_ecx = stream;
    g_edx = TERRAIN_CRC_SAVER;
    g_flag_k = m->flags[0]; g_flag_a = m->flags[1]; g_flag_b = m->flags[2]; g_flag_cf = m->flags[3];
    g_esp = esp + 8u;
}

typedef struct { uint32_t r[12]; } machine;

static machine machine_get(void)
{
    return (machine){{ g_eax, g_ecx, g_edx, g_ebx, g_esp, g_ebp, g_esi, g_edi, g_flag_k, g_flag_a, g_flag_b, g_flag_cf }};
}

static void machine_set(const machine *m)
{
    g_eax = m->r[0]; g_ecx = m->r[1]; g_edx = m->r[2]; g_ebx = m->r[3]; g_esp = m->r[4]; g_ebp = m->r[5];
    g_esi = m->r[6]; g_edi = m->r[7]; g_flag_k = m->r[8]; g_flag_a = m->r[9]; g_flag_b = m->r[10]; g_flag_cf = m->r[11];
}

/* The original's pass over a stream of our own below the stack pointer: does the map still hold? */
static int still_holds(terrain_memo *m)
{
    const machine keep = machine_get();
    const uint32_t stream = (g_esp - 0x100u) & ~15u, cell = stream + STREAM_BYTES;
    const uint32_t start = 0x1234ABCDu;
    memcpy(GPTR(stream), m->stream, STREAM_BYTES);
    MEM32(stream + 0x30u) = cell;
    MEM32(stream + 0x34u) = m->cells == 2 ? cell + 4u : cell;
    MEM32(cell) = MEM32(cell + 4u) = start;
    g_ecx = m->self;
    g_esp = stream - 8u;
    MEM32(g_esp) = 0;
    MEM32(g_esp + 4u) = stream;
    terrain_original();
    const int same = MEM32(cell) == sum_apply(&m->sum[0], start) &&
                     (m->cells == 1 || MEM32(cell + 4u) == sum_apply(&m->sum[1], start));
    machine_set(&keep);
    return same;
}

static double seconds(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + 1e-9 * (double)t.tv_nsec;
}

/* The entries (40 bytes: +4..+Ch the state, +1Ch checksum, +20h flag, +24h sum) as the fast snapshot left them. */
typedef struct { uint32_t bytes, check, flag, sum; uint8_t *data; } entry_copy;

static entry_copy *entries_take(uint32_t table, uint32_t count)
{
    entry_copy *copy = (entry_copy *)calloc(count ? count : 1u, sizeof *copy);
    for (uint32_t i = 0; copy && i < count; ++i) {
        const uint32_t e = table + 40u * i, first = MEM32(e + 4u), bytes = MEM32(e + 12u) - first;
        copy[i].check = MEM32(e + 0x1Cu); copy[i].flag = MEM8(e + 0x20u); copy[i].sum = MEM32(e + 0x24u);
        if (!MEM32(e + 0x18u) || !first || bytes > 1u << 26 || !(copy[i].data = (uint8_t *)malloc(bytes ? bytes : 1u))) continue;
        copy[i].bytes = bytes;
        memcpy(copy[i].data, GPTR(first), bytes);
    }
    return copy;
}

static const char *machine_diff(const machine *a, const machine *b, char *text, size_t size)
{
    static const char names[12][8] = { "eax", "ecx", "edx", "ebx", "esp", "ebp", "esi", "edi", "flag.k", "flag.a", "flag.b", "flag.cf" };
    size_t n = 0;
    for (int i = 0; i < 12; ++i)
        if (a->r[i] != b->r[i]) n += (size_t)snprintf(text + n, size - n, "%s%s %08X/%08X", n ? ", " : "", names[i], a->r[i], b->r[i]);
    return n ? text : "equal";
}

static void snapshot_verify(void_fn snapshot, const machine *entry, uint32_t world)
{
    enum { WORLD_BYTES = 0x84 };            /* the journal's own object up to its pending byte */
    const machine left = machine_get();
    uint8_t own[WORLD_BYTES];
    char text[2][400];
    memcpy(own, GPTR(world), sizeof own);
    const uint32_t table = MEM32(world + 0x1Cu), count = (MEM32(world + 0x20u) - table) / 40u;
    entry_copy *copy = entries_take(table, count);
    const unsigned applied = T.applied, original = T.original;
    T.verify = 1;
    T.applied = T.differ = 0;
    machine_set(entry);
    MEM8(world + 0x80u) = 1;
    snapshot();
    const machine again = machine_get();
    const int own_same = !memcmp(own, GPTR(world), sizeof own);
    unsigned entries = 0, data = 0, check = 0, flag = 0, sum = 0;
    unsigned long long total = 0;
    const int moved = MEM32(world + 0x1Cu) != table || (MEM32(world + 0x20u) - table) / 40u != count;
    for (uint32_t i = 0; copy && !moved && i < count; ++i) {
        const uint32_t e = table + 40u * i, first = MEM32(e + 4u);
        if (copy[i].data) {
            ++entries;
            total += copy[i].bytes;
            data += MEM32(e + 12u) - first != copy[i].bytes || memcmp(GPTR(first), copy[i].data, copy[i].bytes);
        }
        check += MEM32(e + 0x1Cu) != copy[i].check;
        flag += MEM8(e + 0x20u) != copy[i].flag;
        sum += MEM32(e + 0x24u) != copy[i].sum;
        free(copy[i].data);
    }
    free(copy);
    T.active = 0;                           /* and the original after the original: what it does not define itself */
    machine_set(entry);
    MEM8(world + 0x80u) = 1;
    snapshot();
    const machine third = machine_get();
    T.active = 1;
    void_log("[undo-terrain] verify: %u entries (%u with a state, %llu bytes), different states %u, checksums %u, flags %u, "
             "sums %u, table moved %d, journal %s; passes compared %u, different %u", (unsigned)count, entries, total, data, check,
             flag, sum, moved, own_same ? "equal" : "DIFFERS", T.applied, T.differ);
    void_log("[undo-terrain] verify: registers and flags fast/original: %s; original/original: %s",
             machine_diff(&left, &again, text[0], sizeof text[0]), machine_diff(&again, &third, text[1], sizeof text[1]));
    T.verify = 0;
    T.applied = applied;
    T.original = original;
    machine_set(&left);
}

/* Runs 0050C4A0 (thiscall, no arguments, ret); ai_undo_native.c calls it for the outermost one. */
void void_undo_terrain_snapshot(void_fn snapshot)
{
    static void_native_mode_cache original_cache = VOID_NATIVE_MODE_CACHE_INIT, verify_cache = VOID_NATIVE_MODE_CACHE_INIT;
    const uint32_t world = g_ecx;
    if (T.active || !MEM8(world + 0x80u) ||
        void_native_mode_get(&original_cache, "snapshot-terrain-original", "[undo-terrain] original=%d")) {
        snapshot();
        return;
    }
    if (!terrain_original) {                /* the guest's threads run one at a time, so one of them can do this */
        const void_fn found = void_dispatch_find(TERRAIN_SERIALIZE);
        if (found) { terrain_original = found; void_dispatch_add(TERRAIN_SERIALIZE, terrain_serialize); }
    }
    const int verify = void_native_mode_get(&verify_cache, "snapshot-terrain-verify", "[undo-terrain] verify=%d");
    const machine entry = machine_get();
    const double start = seconds();
    T.memo = terrain_original ? (terrain_memo *)calloc(TERRAINS, sizeof *T.memo) : NULL;
    T.active = T.memo != NULL;
    T.original = T.applied = 0;
    snapshot();
    int holds = 1;
    for (int i = 0; T.memo && i < TERRAINS; ++i) {
        terrain_memo *m = &T.memo[i];
        if (m->applied && !(content_same(m) && still_holds(m))) holds = 0;
    }
    if (!holds) {
        const machine left = machine_get();
        T.active = 0;
        machine_set(&entry);
        MEM8(world + 0x80u) = 1;
        snapshot();
        machine_set(&left);
    }
    const double stop = seconds();
    if (T.active && verify) snapshot_verify(snapshot, &entry, world);
    void_log("[undo-terrain] full snapshot in %.0f ms: the terrain summed %u times, its sum used %u times%s", 1e3 * (stop - start),
             T.original, T.applied, holds ? "" : "; the terrain changed on the way, taken again by the original");
    T.active = 0;
    free(T.memo);
    T.memo = NULL;
}
#endif
