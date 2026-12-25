/* Runs of null references in the saving visitors (vector_native.c, grid_native.c).
 * Every world tick commits the undo tracker, which writes two map-sized arrays of object references, nearly
 * all of them null, to CChunklessSerializer and into CWorldCRCSaver. A null costs three to five virtual calls
 * there, only to append the id 0xFFFFFFFE or to do nothing. The includer names the vtables, because
 * port_patches.py maps the addresses of the .c files only:
 *   NULL_CHUNKLESS   CChunklessSerializer
 *   NULL_CRC_SAVER   CWorldCRCSaver
 *   NULL_TRACKER     CRMVersionTracker's reference-id base (+8); its slot 0 returns -2 for a null */
#ifndef VOID_NULL_RUNS_H
#define VOID_NULL_RUNS_H

/* Test this before reading rows or cells: other archives may walk storage that is not there yet. */
static inline int void_null_archive(uint32_t archive)
{
    const uint32_t vtable = MEM32(archive);
    return vtable == NULL_CRC_SAVER || vtable == NULL_CHUNKLESS;
}

/* How many of the `count` elements at `cells` the caller may skip, with the serializer's bytes written here.
 * The last null of a run always stays with the element path: registers, flags and dead stack words are then
 * those of the original. The element that crosses the capacity stays there too, so the stream grows at the
 * same element to the same size. */
static inline uint32_t void_null_run(uint32_t archive, uint32_t cells, int32_t count)
{
    if (count < 2 || !void_null_archive(archive)) return 0;
    uint32_t stream = 0, position = 0, n = (uint32_t)count;
    if (MEM32(archive) == NULL_CHUNKLESS) {
        const uint32_t owner = MEM32(archive + 0x10u);
        stream = MEM32(archive + 0x14u);
        if (MEM32(archive + 0x18u) == 1u || !owner || !stream || MEM32(owner) != NULL_TRACKER) return 0;
        if (MEM8(owner + 4u + MEM32(MEM32(owner + 4u) + 4u) + 7u) & 0x80u) return 0;   /* deleted owner */
        position = MEM32(stream + 0x10u);
        const uint32_t capacity = MEM32(stream + 8u);
        if (capacity < position) return 0;
        const uint32_t room = (capacity - position) / 4u;
        if (n > room + 1u) n = room + 1u;
        if (n < 2u) return 0;
    }
    const uint32_t *cell = (const uint32_t *)GPTR(cells);
    uint32_t run = 0;
    while (run + 8u <= n && !(cell[run] | cell[run + 1u] | cell[run + 2u] | cell[run + 3u] |
                              cell[run + 4u] | cell[run + 5u] | cell[run + 6u] | cell[run + 7u])) run += 8u;
    while (run < n && !cell[run]) run++;
    if (run < 2u) return 0;
    run--;
    if (stream) {
        uint32_t *id = (uint32_t *)GPTR(position);
        for (uint32_t i = 0; i < run; i++) id[i] = 0xFFFFFFFEu;
        position += 4u * run;
        MEM32(stream + 0x10u) = position;
        if (position > MEM32(stream + 0xCu)) MEM32(stream + 0xCu) = position;
    }
    return run;
}
#endif
