/* Guest COM object plumbing. */
#include "com.h"
#include "native_mode.h"

#define MAX_OBJECTS 65536
static void *objects[MAX_OBJECTS];
static uint32_t object_hint = 1;
static pthread_mutex_t com_lock = PTHREAD_MUTEX_INITIALIZER;

/* The host object's address stands in the guest object behind its index, in the cache line the caller has just read the
 * vtable from. The tables below cost two reads that miss (1.4 % of the game's thread on the map of 1.6, a Mali-G76 phone,
 * 2026-12-24). The word is mixed with the object's own address, so other memory gives no address between the lowest and
 * the highest object made so far, and whatever does is still asked for its guest address.
 * The file com-direct-original with 1 keeps to the tables. */
static int com_direct;
static uint64_t com_lowest = UINT64_MAX, com_highest;
static inline uint64_t com_mix(uint32_t guest) { return (uint64_t)guest * 0x9E3779B97F4A7C15ull; }
static inline void *com_direct_host(uint32_t guest)
{
    uint64_t word;
    memcpy(&word, GPTR(guest + 8u), sizeof word);
    word ^= com_mix(guest);
    return word & 7u || word < com_lowest || word > com_highest ? NULL : (void *)(uintptr_t)word;
}
static void com_direct_set(uint32_t guest, const void *object)
{
    const uint64_t word = (uint64_t)(uintptr_t)object;
    if (word) {                                       /* before the guest can know the object */
        pthread_mutex_lock(&com_lock);
        if (word < com_lowest) com_lowest = word;
        if (word > com_highest) com_highest = word;
        pthread_mutex_unlock(&com_lock);
    }
    const uint64_t mixed = word ^ com_mix(guest);
    memcpy(GPTR(guest + 8u), &mixed, sizeof mixed);
}

uint32_t void_com_vtable(void_com_class *cls)
{
    if (cls->vtable) return cls->vtable;
    uint32_t vt = void_galloc(4u * (uint32_t)cls->count);
    for (int i = 0; i < cls->count; ++i) {
        char *name = (char *)malloc(96);
        snprintf(name, 96, "%s#%d", cls->name, i);
        MEM32(vt + 4u * (uint32_t)i) = void_thunk(cls->methods[i], name);
    }
    cls->vtable = vt;
    return vt;
}

uint32_t void_com_wrap(void_com_object *object, void_com_class *cls, uint32_t extra_guest)
{
    static void_native_mode_cache tables = VOID_NATIVE_MODE_CACHE_INIT;
    const int direct = !void_native_mode_get(&tables, "com-direct-original", "[com] direct original=%d (cached for this process)");
    pthread_mutex_lock(&com_lock);
    com_direct = direct;
    uint32_t index = 0;
    for (uint32_t n = 0; n < MAX_OBJECTS; ++n) {
        uint32_t i = (object_hint + n) % MAX_OBJECTS;
        if (i && !objects[i]) { index = i; break; }
    }
    if (!index) void_fatal("COM object table full");
    objects[index] = object;
    object_hint = index + 1;
    pthread_mutex_unlock(&com_lock);
    uint32_t guest = void_galloc(16u + extra_guest);
    MEM32(guest) = void_com_vtable(cls);
    MEM32(guest + 4) = index;
    com_direct_set(guest, object);
    object->cls = cls;
    object->guest = guest;
    object->refs = 1;
    return guest;
}

void *void_com_host(uint32_t guest)
{
    if (com_direct && guest >= 0x10000u && guest <= 0xFFFFFFF0u) {
        void *object = com_direct_host(guest);
        if (object && ((void_com_object *)object)->guest == guest) return object;
    }
    /* The last objects looked up, by guest address (a frame's COM calls name a few hundred objects; the
     * readability check and the guest's index cost 1.35 % of the game's thread on the map, the test tablet
     * 2026-11-21; every edition since 2026-11-22). A hit is still checked against the object table, which a
     * release clears. */
    static struct { uint32_t guest, index; } com_cache[1024];
    uint32_t slot = (guest >> 3) & 1023u;
    if (guest && com_cache[slot].guest == guest) {
        void *hit = objects[com_cache[slot].index];
        if (hit && ((void_com_object *)hit)->guest == guest) return hit;
    }
    if (!guest || !void_vm_readable(guest, 8)) void_lift_trap(g_cur_func, "COM call on an invalid object");
    uint32_t index = MEM32(guest + 4);
    void *object = index && index < MAX_OBJECTS ? objects[index] : NULL;
    if (!object || ((void_com_object *)object)->guest != guest) void_lift_trap(g_cur_func, "COM call on a released object");
    com_cache[slot].guest = guest;
    com_cache[slot].index = index;
    return object;
}

uint32_t void_com_addref(void_com_object *object) { return (uint32_t)++object->refs; }

uint32_t void_com_release(void_com_object *object)
{
    int refs = --object->refs;
    if (refs > 0) return (uint32_t)refs;
    uint32_t guest = object->guest;
    pthread_mutex_lock(&com_lock);
    objects[MEM32(guest + 4)] = NULL;
    pthread_mutex_unlock(&com_lock);
    MEM32(guest) = 0;
    MEM32(guest + 4) = 0;
    com_direct_set(guest, NULL);
    void_gfree(guest);
    if (object->destroy) object->destroy(object);
    else free(object);
    return 0;
}

int void_guid_equal(uint32_t guid_va, const uint8_t guid[16])
{
    return guid_va && !memcmp(GPTR(guid_va), guid, 16);
}

void void_guid_format(uint32_t g, char out[40])
{
    if (!g) { strcpy(out, "(null)"); return; }
    snprintf(out, 40, "{%08X-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X}", MEM32(g), MEM16(g + 4), MEM16(g + 6),
        MEM8(g + 8), MEM8(g + 9), MEM8(g + 10), MEM8(g + 11), MEM8(g + 12), MEM8(g + 13), MEM8(g + 14), MEM8(g + 15));
}
