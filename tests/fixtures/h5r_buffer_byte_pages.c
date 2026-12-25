/* Frozen pre-flush1 production buffer implementation, for differential tests. */
/* ================================================================= buffers */
static void_com_class vbuffer_class, ibuffer_class;

static void buffer_destroy(void_com_object *o)
{
    h5r_buffer *b = (h5r_buffer *)o;
    if (h5r_dev && h5r_dev->be && b->backend) h5r_dev->be->buffer_destroy(h5r_dev, b);
    if (b->shadow) void_gfree(b->shadow);
    free(b->dirty_pages);
    free(b->mirror);
    free(b);
}

uint32_t h5r_buffer_create(h5r_device *d, int index, uint32_t length, uint32_t usage, uint32_t format, uint32_t pool)
{
    if (!length) return 0;
    h5r_buffer *b = (h5r_buffer *)calloc(1, sizeof *b);
    b->dev = d; b->index = index; b->size = length; b->usage = usage; b->format = format; b->pool = pool;
    b->shadow = void_galloc(length);
    if (!b->shadow) { free(b); return 0; }
    b->dirty_lo = 0xFFFFFFFFu;
    b->backend = d->be->buffer_create(d, b);
    if (!b->backend) { void_gfree(b->shadow); free(b); return 0; }
    uint32_t guest = void_com_wrap(&b->com, index ? &ibuffer_class : &vbuffer_class, 0);
    b->com.destroy = buffer_destroy;
    return guest;
}

#define BUFFER_PAGE_SIZE 4096u
static void buffer_dirty_pages(h5r_buffer *b, uint32_t lo, uint32_t hi)
{
    if (!b->dirty_pages || lo >= hi) return;
    if (!lo && hi == b->size) {
        memset(b->dirty_pages, 1, b->page_count); b->dirty_page_count = b->page_count;
        return;
    }
    uint32_t first = lo / BUFFER_PAGE_SIZE, last = (hi - 1u) / BUFFER_PAGE_SIZE;
    for (uint32_t page = first; page <= last; ++page) {
        if (!b->dirty_pages[page]) { b->dirty_pages[page] = 1; ++b->dirty_page_count; }

    }
}

/* Every pending byte (no paging) to the GPU, with the lock's renaming rule. */
static void buffer_flush_all(h5r_buffer *b)
{
    if (b->dirty_lo >= b->dirty_hi) return;
    int mode = b->discard_pending ? H5R_WRITE_DISCARD : !b->overwrite_pending ? H5R_WRITE_NOOVERWRITE : H5R_WRITE_PLAIN;
    if (b->dirty_hi - b->dirty_lo >= (256u << 10)) {
        static int logged;
        if (logged++ < 24)
            H5R_LOG("%s buffer %u KiB (usage %X pool %u) uploads %u KiB at %u, mode %d (frame %u)", b->index ? "index" : "vertex",
                b->size >> 10, b->usage, b->pool, (b->dirty_hi - b->dirty_lo) >> 10, b->dirty_lo, mode, b->dev->frame);
    }
    b->dev->be->buffer_write(b->dev, b, b->dirty_lo, b->dirty_hi - b->dirty_lo,
        (const uint8_t *)GPTR(b->shadow) + b->dirty_lo, mode);
    b->dev->upload_bytes += b->dirty_hi - b->dirty_lo;
    if (b->span_tracked) {
        b->dev->upload_pool += b->dirty_hi - b->dirty_lo;
        h5r_pool_uploaded(b, b->dirty_lo, b->dirty_hi - b->dirty_lo);
    }
    b->dirty_lo = 0xFFFFFFFFu;
    b->dirty_hi = 0;
    b->discard_pending = 0;
    b->overwrite_pending = 0;
}

void h5r_buffer_flush(h5r_buffer *b, uint32_t lo, uint32_t hi)
{
    if (!b->dirty_pages) { buffer_flush_all(b); return; }
    if (hi > b->size) hi = b->size;
    if (lo >= hi || !b->dirty_page_count) return;
    if (b->discard_pending) {
        /* The DISCARD renames the buffer once; the pages follow from the copy. */
        b->dev->be->buffer_write(b->dev, b, 0, 0, NULL, H5R_WRITE_DISCARD);
        b->discard_pending = 0;
    }
    uint32_t page = lo / BUFFER_PAGE_SIZE, end = (hi - 1u) / BUFFER_PAGE_SIZE + 1u;
    while (page < end) {
        if (!b->dirty_pages[page]) { ++page; continue; }
        uint32_t start = page * BUFFER_PAGE_SIZE;
        do {
            b->dirty_pages[page++] = 0; --b->dirty_page_count;
        } while (page < end && b->dirty_pages[page]);
        uint32_t stop = page == b->page_count ? b->size : page * BUFFER_PAGE_SIZE;
        /* A page's unchanged bytes are the GPU's own values: writing them in place is harmless. */
        b->dev->be->buffer_write(b->dev, b, start, stop - start, (const uint8_t *)GPTR(b->shadow) + start,
            b->overwrite_pending ? H5R_WRITE_PLAIN : H5R_WRITE_NOOVERWRITE);
        b->dev->upload_bytes += stop - start;
        if (b->span_tracked) {
            b->dev->upload_pool += stop - start;
            h5r_pool_uploaded(b, start, stop - start);
        }
        if (stop - start >= (256u << 10)) {
            static int logged;
            if (logged++ < 24)
                H5R_LOG("%s buffer %u KiB (usage %X pool %u, pages) uploads %u KiB at %u for a draw reading %u..%u (frame %u)",
                    b->index ? "index" : "vertex", b->size >> 10, b->usage, b->pool, (stop - start) >> 10, start, lo, hi,
                    b->dev->frame);
        }
    }
    if (!b->dirty_page_count) { b->dirty_lo = 0xFFFFFFFFu; b->dirty_hi = 0; b->overwrite_pending = 0; }
}

static void buffer_pages_start(h5r_buffer *b)
{
    if (b->dirty_pages) return;
    uint32_t pages = b->size / BUFFER_PAGE_SIZE + (b->size % BUFFER_PAGE_SIZE != 0);
    b->dirty_pages = (uint8_t *)calloc(pages, 1);
    if (!b->dirty_pages) return;
    b->page_count = pages;
    buffer_dirty_pages(b, b->dirty_lo, b->dirty_hi);
}

void h5r_buffer_mark(h5r_buffer *b, uint32_t lo, uint32_t hi)
{
    if (hi > b->size) hi = b->size;
    if (lo >= hi) return;
    buffer_dirty_pages(b, lo, hi);
    if (lo < b->dirty_lo) b->dirty_lo = lo;
    if (hi > b->dirty_hi) b->dirty_hi = hi;
}

h5r_buffer *h5r_buffer_of(uint32_t guest)
{
    if (!guest || !void_vm_readable(guest, 8)) return NULL;
    void_com_object *o = (void_com_object *)void_com_host(guest);
    return o && (o->cls == &vbuffer_class || o->cls == &ibuffer_class) ? (h5r_buffer *)o : NULL;
}

#define BUF ((h5r_buffer *)void_com_host(THIS_))
COM_METHOD(buf, QueryInterface, 3)
{
    h5r_buffer *b = BUF;
    if (void_guid_equal(ARG(1), b->index ? IID_IDirect3DIndexBuffer9 : IID_IDirect3DVertexBuffer9) ||
        void_guid_equal(ARG(1), IID_IDirect3DResource9) || void_guid_equal(ARG(1), IID_IUnknown)) {
        void_com_addref(&b->com); MEM32(ARG(2)) = THIS_; return 0;
    }
    MEM32(ARG(2)) = 0;
    return E_NOINTERFACE_;
}
COM_METHOD(buf, AddRef, 1) { return void_com_addref(&BUF->com); }
COM_METHOD(buf, Release, 1) { return void_com_release(&BUF->com); }
COM_METHOD(buf, GetDevice, 2) { h5r_buffer *b = BUF; void_com_addref(&b->dev->com); MEM32(ARG(1)) = b->dev->com.guest; return D3D_OK; }
COM_METHOD(buf, SetPrivateData, 5) { return D3D_OK; }
COM_METHOD(buf, GetPrivateData, 4) { return D3DERR_NOTFOUND; }
COM_METHOD(buf, FreePrivateData, 2) { return D3D_OK; }
COM_METHOD(buf, SetPriority, 2) { return 0; }
COM_METHOD(buf, GetPriority, 1) { return 0; }
COM_METHOD(buf, PreLoad, 1) { return 0; }
COM_METHOD(buf, GetType, 1) { return BUF->index ? D3DRTYPE_INDEXBUFFER : D3DRTYPE_VERTEXBUFFER; }

COM_METHOD(buf, Lock, 5)
{
    h5r_buffer *b = BUF;
    uint32_t offset = ARG(1), size = ARG(2), out = ARG(3), flags = ARG(4);
    if (offset > b->size) return D3DERR_INVALIDCALL;
    if (!size || size > b->size - offset) size = b->size - offset;
    if (!(flags & D3DLOCK_READONLY) && h5r_pool_locking && h5r_pool_mode > 0 && !b->index && !offset &&
        size == b->size && (flags & (D3DLOCK_NOOVERWRITE | D3DLOCK_DISCARD)) && b->size >= 4 * BUFFER_PAGE_SIZE) {
        /* The user-geometry pool mapped by its logical allocation lock (h5r_pool.c): the allocations mark
           their own spans; a DISCARD renames the GPU copy and the whole buffer follows from the guest copy. */
        buffer_pages_start(b);
        if (b->dirty_pages) {
            if (!b->span_tracked) H5R_LOG("user-geometry pool: vertex buffer %u KiB follows its allocations", b->size >> 10);
            b->span_tracked = 1;
            if (flags & D3DLOCK_DISCARD) {
                b->discard_pending = 1;
                h5r_buffer_mark(b, 0, b->size);
                ++b->dev->pool_discards;
            }
            ++b->locks;
            MEM32(out) = b->shadow;
            return D3D_OK;
        }
    }
    if (!(flags & D3DLOCK_READONLY)) {
        /* A pooled allocator locks the whole buffer with NOOVERWRITE and writes a
         * few suballocations: keep the unconsumed pages dirty (research/buffer-lock-contract.md). */
        if (!b->dirty_pages && !offset && size == b->size && (flags & D3DLOCK_NOOVERWRITE) && b->size >= 4 * BUFFER_PAGE_SIZE) {
            uint32_t pages = b->size / BUFFER_PAGE_SIZE + (b->size % BUFFER_PAGE_SIZE != 0);
            b->dirty_pages = (uint8_t *)calloc(pages, 1);
            if (b->dirty_pages) {
                b->page_count = pages;
                buffer_dirty_pages(b, b->dirty_lo, b->dirty_hi);
            }
        }
        if (offset < b->dirty_lo) b->dirty_lo = offset;
        if (offset + size > b->dirty_hi) b->dirty_hi = offset + size;
        if (flags & D3DLOCK_DISCARD) {
            b->discard_pending = 1;
            buffer_dirty_pages(b, 0, b->size);
        } else if (!(flags & D3DLOCK_NOOVERWRITE)) b->overwrite_pending = 1;
        buffer_dirty_pages(b, offset, offset + size);
    }
    ++b->locks;
    MEM32(out) = b->shadow + offset;
    return D3D_OK;
}

COM_METHOD(buf, Unlock, 1)
{
    h5r_buffer *b = BUF;
    if (!b->locks) return D3DERR_INVALIDCALL;
    /* A dynamic buffer waits for its draws: those on stream 0 read the guest copy directly
       (h5r_draw.c stream_dynamic), the others flush what they read (flush_streams). */
    if (--b->locks == 0 && !b->dirty_pages && !(b->usage & D3DUSAGE_DYNAMIC)) buffer_flush_all(b);
    return D3D_OK;
}

COM_METHOD(buf, GetDesc, 2)
{
    h5r_buffer *b = BUF;
    uint32_t d = ARG(1);
    MEM32(d) = b->index ? b->format : 100u;          /* D3DFMT_VERTEXDATA */
    MEM32(d + 4) = b->index ? D3DRTYPE_INDEXBUFFER : D3DRTYPE_VERTEXBUFFER;
    MEM32(d + 8) = b->usage; MEM32(d + 12) = b->pool; MEM32(d + 16) = b->size;
    if (!b->index) MEM32(d + 20) = b->format;          /* FVF */
    return D3D_OK;
}

static const void_fn buffer_methods[] = {
    buf_QueryInterface, buf_AddRef, buf_Release, buf_GetDevice, buf_SetPrivateData, buf_GetPrivateData,
    buf_FreePrivateData, buf_SetPriority, buf_GetPriority, buf_PreLoad, buf_GetType, buf_Lock, buf_Unlock, buf_GetDesc,
};
static void_com_class vbuffer_class = { "IDirect3DVertexBuffer9", 14, buffer_methods, 0 };
static void_com_class ibuffer_class = { "IDirect3DIndexBuffer9", 14, buffer_methods, 0 };

