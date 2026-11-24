/* The engine's user-geometry pool on the native renderers, in all three editions. The addresses here are
 * Tribes of the East 3.1's; the legacy contracts map them (config/<edition>.patches.json): 1.6 and 2.1
 * have the same Lock and Unlock (0x00B2ADA0/0x00B2AE10, 0x00AD0540/0x00AD05B0) in the same six-slot
 * vtables (E550C4/E55124, E27684/E276E4), reached only through them; only 1.6's physical map 0x00B2ADC0
 * lacks 3.1's check of the buffer's Lock result (tests/test_legacy_native_render.py).
 *
 * NGfx::CUserGeometry keeps its vertices in a CLinearBuffer: one 26 MiB dynamic vertex
 * buffer locked whole with NOOVERWRITE (DISCARD when the allocator restarts) and written through logical
 * allocations (research/buffer-lock-contract.md). The whole lock says nothing about what is written, so
 * every draw used to gather the vertices its indices name into the stream ring (h5r_draw.c
 * stream_dynamic): 2.6 M indices and ~36 MiB a frame on the adventure map, a fifth of the game's thread
 * on the Mali-G615 tablet (2026-11-21).
 *
 * The allocations' interface (vtables E8BF40 and E8BFA0) has the logical Lock at slot 4 (0x00C3A3C0)
 * and Unlock at slot 5 (0x00C3A430), reached only through those vtables, so dispatch hooks see every
 * call. ECX is the interface, allocation B + 16: +8 the allocator A, +12 the first vertex, +16 the
 * rounded capacity, +20 the vertices asked for, +24 the lock count; A+12 the physical record P, A+24
 * the stride; P+12 the Direct3D buffer. Lock returns P's mapping (P+20, mapped through 0x00C3A3E0 with
 * the whole lock when P is unmapped) plus first * stride.
 *
 * With the hooks the physical lock marks nothing; each logical Lock and Unlock marks its allocation's
 * bytes dirty (Unlock again: the engine unmaps the physical buffer before every draw, 0x00C329D0, while
 * an allocation may still be written), and the draws flush the dirty pages and read the GPU copy with
 * the game's own indices. A DISCARD lock still marks the whole buffer (its old allocations may be drawn
 * again only if rewritten, but the guest copy keeps them and the old renderers drew them).
 *
 * debug.homm5.h5r_pool: 0 the per-draw gather as before; 2 also checks every pool draw's vertices
 * against the guest copy after the flush ("[h5r] pool mismatch": a write outside a logical lock). */
#include "h5r_internal.h"
#include <sys/system_properties.h>

enum { POOL_LOCK_VA = 0x00C3A3C0u, POOL_UNLOCK_VA = 0x00C3A430u };

int h5r_pool_mode = 1;
int h5r_pool_locking;
static void_fn lock_original, unlock_original;

/* The span of the allocation whose interface is `self`, on its physical buffer. */
static void pool_mark(uint32_t self)
{
    uint32_t a = MEM32(self + 8), start = MEM32(self + 12), cap = MEM32(self + 16), count = MEM32(self + 20);
    if (!a || !void_vm_readable(a, 28)) return;
    uint32_t p = MEM32(a + 12), stride = MEM32(a + 24);
    if (!p || !stride || !void_vm_readable(p, 16)) return;
    h5r_buffer *b = h5r_buffer_of(MEM32(p + 12));
    if (!b || !b->span_tracked) return;          /* mapped another way: its whole lock marked it */
    uint32_t n = cap > count ? cap : count;
    uint64_t lo = (uint64_t)start * stride, hi = lo + (uint64_t)n * stride;
    if (hi > b->size) hi = b->size;
    if (lo >= hi) return;
    h5r_buffer_mark(b, (uint32_t)lo, (uint32_t)hi);
    ++b->dev->pool_spans;
}

static void pool_lock_hook(void)
{
    uint32_t self = g_ecx;
    ++h5r_pool_locking;
    lock_original();
    --h5r_pool_locking;
    pool_mark(self);
}

static void pool_unlock_hook(void)
{
    uint32_t self = g_ecx;
    unlock_original();
    pool_mark(self);
}

void h5r_pool_install(void)
{
    static int done;
    if (done) return;
    done = 1;
    char v[PROP_VALUE_MAX] = "";
    __system_property_get("debug.homm5.h5r_pool", v);
    if (v[0]) h5r_pool_mode = atoi(v);
    if (h5r_pool_mode <= 0) { H5R_LOG("user-geometry pool: per-draw gather"); return; }
    lock_original = void_dispatch_find(POOL_LOCK_VA);
    unlock_original = void_dispatch_find(POOL_UNLOCK_VA);
    if (!lock_original || !unlock_original) {
        h5r_pool_mode = 0;
        H5R_LOG("user-geometry pool: no lifted 0x%08X/0x%08X, per-draw gather", POOL_LOCK_VA, POOL_UNLOCK_VA);
        return;
    }
    void_dispatch_add(POOL_LOCK_VA, pool_lock_hook);
    void_dispatch_add(POOL_UNLOCK_VA, pool_unlock_hook);
    H5R_LOG("user-geometry pool: allocation spans%s", h5r_pool_mode >= 2 ? ", every draw checked" : "");
}

/* ---------------------------------------------------------------- check */
/* The GPU copy as the uploads left it (mode 2 only). */
void h5r_pool_uploaded(h5r_buffer *b, uint32_t offset, uint32_t size)
{
    if (h5r_pool_mode < 2 || !b->span_tracked) return;
    if (!b->mirror) {
        b->mirror = (uint8_t *)calloc(1, b->size);
        if (!b->mirror) return;
    }
    if (offset < b->size) memcpy(b->mirror + offset, (const uint8_t *)GPTR(b->shadow) + offset,
                                 size > b->size - offset ? b->size - offset : size);
}

/* After flush_streams: every vertex the draw's indices name equals what was uploaded. */
void h5r_pool_check(h5r_device *d, const h5r_draw *draw)
{
    if (h5r_pool_mode < 2 || draw->up_vertices || !draw->indexed) return;
    h5r_buffer *vb = (h5r_buffer *)d->st.streams[0], *ib = (h5r_buffer *)d->st.indices;
    if (!vb || !vb->span_tracked || !vb->mirror || !ib) return;
    uint32_t stride = d->st.stream_stride[0], offset = d->st.stream_offset[0], isize = ib->format == 102 ? 4u : 2u;
    if (!stride || (uint64_t)(draw->start + draw->count) * isize > ib->size) return;
    const uint8_t *idx = (const uint8_t *)GPTR(ib->shadow) + (size_t)draw->start * isize;
    const uint8_t *guest = (const uint8_t *)GPTR(vb->shadow);
    static uint32_t logged;
    for (uint32_t i = 0; i < draw->count; ++i) {
        uint32_t v = isize == 4 ? ((const uint32_t *)idx)[i] : ((const uint16_t *)idx)[i];
        uint64_t at = (uint64_t)offset + ((uint64_t)(int64_t)draw->base_vertex + v) * stride;
        if (at + stride > vb->size) continue;
        if (memcmp(guest + at, vb->mirror + at, stride)) {
            ++d->pool_mismatch;
            if (logged++ < 32)
                H5R_LOG("pool mismatch: frame %u, vertex %u at byte %u of %u KiB (stride %u, draw of %u indices)",
                        d->frame, v, (uint32_t)at, vb->size >> 10, stride, draw->count);
            memcpy(vb->mirror + at, guest + at, stride);      /* one report a vertex */
        }
    }
}
