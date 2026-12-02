/* Converted textures (android/texconv) through the engine's own DDS loader.
 *
 * NGScene::CFileTexture (0x00A9DF80) reads a DDS and asks 0x00A9CDC0 for the
 * engine format code of its header: DXT1..5 are 1..5, anything else 6
 * (A8R8G8B8). It then creates (or takes from its LRU set) a D3D texture of
 * that format and copies the levels into it block row by block row. A
 * converted DDS keeps its original DXT layout (each level in the original
 * format's block slots) with GPU-native blocks at the start of every slot, a
 * port FourCC and a marker. For it the code is the original DXT's, and the
 * D3D texture the loader locks next stores the native blocks instead
 * (d3d9_resource.c: texture_set_storage via d3d_native_take).
 *
 * NGScene::CSWTextureData (0x00CC5F50) needs CPU pixels for the spellbook.
 * Decode compressed DDSs with the existing converter, then let its original
 * uncompressed loader build the CPU image. Both bodies are NATIVE_OVERRIDES
 * of tools/build_android.py, so direct calls reach them too. */
#include "host.h"
#include "d3d9_internal.h"
#if defined(__ANDROID__)
#include <dlfcn.h>
#include <errno.h>
#include <unistd.h>
#endif

void sub_00A9CDC0_lifted(void);
void sub_00CC5F50_lifted(void);
void void_shadow_texture_loaded(void);

static struct {
    const d3d_native_format *native;
    uint32_t width, height, fourcc;
} pending;

#if defined(__ANDROID__)
int void_file_has_mod_textures(uint32_t handle);
uint8_t *void_file_mod_texture(uint32_t handle, uint32_t offset, uint32_t crc, uint32_t bytes);
void sub_0047BC70(void);
static int open_software_texture(uint32_t handle, uint32_t entry);

/* CZipArchive::OpenEntry (ToE 0x0047BC70). Keep the engine's chosen archive
 * and entry, and use the same owning memory stream as its inflate path. */
void void_open_mod_texture(void)
{
    uint32_t zip = g_ecx, handle = MEM32(zip + 0x18);
    if (void_file_has_mod_textures(handle)) {
        uint32_t entry = MEM32(MEM32(zip + 0x0C) + 4 * ARG(0));
        uint32_t bytes = MEM32(entry + 0x18);
        uint8_t *dds = void_file_mod_texture(handle, MEM32(entry + 0x2A), MEM32(entry + 0x10), bytes);
        if (dds) {
            uint32_t fourcc;
            memcpy(&fourcc, dds + 84, sizeof fourcc);
            uint32_t stream_size = 0x18;
            uint32_t stream = d3d_native_supported(d3d_native_find(fourcc))
                ? void_call_guest(0x00878FD0u, 1, &stream_size, 0) : 0;
            if (stream) {
                void_call_guest_this(0x004034D0u, stream, 0, NULL);
                void_call_guest_this(0x008C7610u, stream, 1, &bytes);
                uint32_t target = MEM32(stream + 4);
                if (target) {
                    memcpy(GPTR(target), dds, bytes);
                    free(dds);
                    static int logged;
                    if (!logged++) void_log("[texture] using a converted mod texture");
                    g_eax = stream;
                    g_esp += 8;
                    return;
                }
                uint32_t destroy = 1;
                void_call_guest_this(0x00403500u, stream, 1, &destroy);
            }
            free(dds);
        }
    }
    /* The base bank is a stored ZIP, and may be the only remaining copy.
     * Decode the engine's exact winning entry, never search another archive. */
    uint32_t entry = MEM32(MEM32(zip + 0x0C) + 4 * ARG(0));
    if (open_software_texture(handle, entry)) { g_esp += 8; return; }
    g_ecx = zip;
    sub_0047BC70();
}
#endif

static int dxt_code(uint32_t fourcc)
{
    switch (fourcc) {
    case FOURCC('D', 'X', 'T', '1'): return 1;
    case FOURCC('D', 'X', 'T', '2'): return 2;
    case FOURCC('D', 'X', 'T', '3'): return 3;
    case FOURCC('D', 'X', 'T', '4'): return 4;
    case FOURCC('D', 'X', 'T', '5'): return 5;
    default: return 0;
    }
}

/* thiscall(DDSURFACEDESC2 *desc), RET: the engine format code. The desc is the
 * DDS header after its magic (texconv.h offsets minus 4). */
void sub_00A9CDC0(void)
{
    pending.native = NULL;
    uint32_t desc = g_ecx;
    int readable = void_vm_readable(desc, 124);
    /* This path processes a DDS payload after the stream becomes ready, including on DXVK. */
    if (readable && MEM32(desc) == 124) void_shadow_texture_loaded();
    if (readable && (MEM32(desc + 76) & 4u) && MEM32(desc + 32) == FOURCC('H', '5', 'T', 'C')) {
        const d3d_native_format *native = d3d_native_find(MEM32(desc + 80));
        uint32_t original = MEM32(desc + 40);
        int code = dxt_code(original);
        /* Unsupported cache entries must have become BGRA at OpenEntry.
         * Never label native blocks DXT if a caller bypassed that route. */
        if (!d3d_native_supported(native) || !code || MEM32(desc + 36) != 2)
            void_fatal("[texture] invalid or unsupported converted DDS bypassed CPU decoding");
        if (native && code) {
            pending.native = native;
            pending.width = MEM32(desc + 12);
            pending.height = MEM32(desc + 8);
            pending.fourcc = original;
            g_eax = (uint32_t)code;
            g_esp += 4;
            return;
        }
    }
    sub_00A9CDC0_lifted();
}

#if defined(__ANDROID__)
/* A BGRA DDS keeps the original loaders' mip/face allocation and ownership. */
static uint32_t software_dds_data(const uint8_t *source, uint32_t size, int allow_cube,
                                  uint32_t *bytes, uint32_t *consumed)
{
    uint32_t header[32];
    if (size < sizeof header) return 0;
    memcpy(header, source, sizeof header);
    uint32_t caps2 = header[28], faces = caps2 & 0x200u ? 6u : 1u;
    if (header[0] != FOURCC('D', 'D', 'S', ' ') || header[1] != 124 || !(header[20] & 4u) ||
        (caps2 & 0x200000u) || (faces == 6 && (!allow_cube || (caps2 & 0xFC00u) != 0xFC00u))) return 0;
    int converted = header[9] == FOURCC('H', '5', 'T', 'C');
    uint32_t original = header[converted ? 11 : 21];
    if (!dxt_code(original) || (converted && (header[10] != 2 || !d3d_native_find(header[21])))) return 0;
    uint32_t width = header[4], height = header[3];
    uint32_t levels = header[7] ? header[7] : 1;
    if (!width || !height || width > 16384 || height > 16384 || levels > 15 ||
        (converted && levels != header[12])) return 0;
    uint64_t decoded = 128, packed = 128;
    uint32_t w = width, h = height;
    for (uint32_t l = 0; l < levels; ++l) {
        decoded += (uint64_t)w * h * 4;
        packed += (uint64_t)((w + 3) / 4) * ((h + 3) / 4) * (original == FOURCC('D', 'X', 'T', '1') ? 8u : 16u);
        if (w == 1 && h == 1 && l + 1 < levels) return 0;
        w = w > 1 ? w / 2 : 1; h = h > 1 ? h / 2 : 1;
    }
    decoded = 128 + (decoded - 128) * faces;
    packed = 128 + (packed - 128) * faces;
    if (packed > size || decoded > UINT32_MAX) return 0;
    typedef int (*decode_fn)(const uint8_t *, uint64_t, uint32_t, uint32_t, uint8_t *);
    typedef int (*dxt_fn)(uint32_t, const uint8_t *, uint32_t, uint32_t, uint8_t *);
    static decode_fn decode;
    static dxt_fn decode_dxt;
    if (converted ? !decode : !decode_dxt) {
        void *library = dlopen("libtexconv.so", RTLD_NOW | RTLD_LOCAL);
        if (library) {
            decode = (decode_fn)dlsym(library, "texconv_decode_converted_face");
            decode_dxt = (dxt_fn)dlsym(library, "texconv_decode_dxt");
        }
        if (converted ? !decode : !decode_dxt) { void_log("[texture] cannot load CPU texture decoder"); return 0; }
    }
    uint32_t data = void_galloc((uint32_t)decoded);
    if (!data) return 0;
    memcpy(GPTR(data), source, 128);
    memset((uint8_t *)GPTR(data) + 32, 0, 44);
    MEM32(data + 8) = (MEM32(data + 8) & ~0x80000u) | 8u;
    MEM32(data + 20) = width * 4;
    MEM32(data + 80) = 0x41; MEM32(data + 84) = 0; MEM32(data + 88) = 32;
    MEM32(data + 92) = 0x00FF0000; MEM32(data + 96) = 0x0000FF00;
    MEM32(data + 100) = 0x000000FF; MEM32(data + 104) = 0xFF000000;
    uint32_t at = 128, offset = 128;
    for (uint32_t face = 0; face < faces; ++face) {
        w = width; h = height;
        for (uint32_t l = 0; l < levels; ++l) {
            uint8_t *pixels = (uint8_t *)GPTR(data + at);
            int failed = converted ? decode(source, size, face, l, pixels)
                : decode_dxt(original, source + offset, w, h, pixels);
            if (failed) { void_gfree(data); return 0; }
            for (uint32_t i = 0; i < w * h; ++i) {
                uint8_t red = pixels[i * 4]; pixels[i * 4] = pixels[i * 4 + 2]; pixels[i * 4 + 2] = red;
            }
            at += w * h * 4;
            offset += ((w + 3) / 4) * ((h + 3) / 4) * (original == FOURCC('D', 'X', 'T', '1') ? 8u : 16u);
            w = w > 1 ? w / 2 : 1; h = h > 1 ? h / 2 : 1;
        }
    }
    *bytes = (uint32_t)decoded; *consumed = (uint32_t)packed;
    return data;
}

static uint32_t software_dds(uint32_t source, uint32_t size, uint32_t *bytes, uint32_t *consumed)
{
    return void_vm_readable(source, size) ? software_dds_data((const uint8_t *)GPTR(source), size, 0, bytes, consumed) : 0;
}

/* Positional reads leave the original archive stream's seek position alone. */
static int texture_read(int fd, void *target, uint32_t bytes, uint64_t offset)
{
    uint8_t *out = (uint8_t *)target;
    while (bytes) {
        ssize_t got = pread(fd, out, bytes, (off_t)offset);
        if (got < 0 && errno == EINTR) continue;
        if (got <= 0) return 0;
        out += got; bytes -= (uint32_t)got; offset += (uint64_t)got;
    }
    return 1;
}

/* 0: ordinary/supported entry, use the original OpenEntry. 1: handled,
 * including a NULL stream on failure after recognizing an unsupported DDS.
 * Only the saved cache's documented stored ZIP layout is intercepted. */
static int open_software_texture(uint32_t handle, uint32_t entry)
{
    /* All three ASTC footprints share the LDR capability. Keep the existing
     * archive fast path free of additional reads on a fully capable GPU. */
    if (d3d_native_supported(d3d_native_find(FOURCC('H', '5', 'A', '4'))) &&
        d3d_native_supported(d3d_native_find(FOURCC('H', '5', 'E', '1'))) &&
        d3d_native_supported(d3d_native_find(FOURCC('H', '5', 'E', '2')))) return 0;
    uint32_t bytes = MEM32(entry + 0x18), header[32];
    if (bytes < sizeof header) return 0;
    int fd = void_file_host_fd(handle);
    uint8_t local[30];
    uint64_t offset = MEM32(entry + 0x2A);
    if (fd < 0 || !texture_read(fd, local, sizeof local, offset) ||
        memcmp(local, "PK\003\004", 4) || local[8] || local[9]) return 0;
    offset += 30u + (uint32_t)local[26] + ((uint32_t)local[27] << 8) +
        (uint32_t)local[28] + ((uint32_t)local[29] << 8);
    if (!texture_read(fd, header, sizeof header, offset) || header[0] != FOURCC('D', 'D', 'S', ' ') ||
        header[9] != FOURCC('H', '5', 'T', 'C') || d3d_native_supported(d3d_native_find(header[21]))) return 0;
    g_eax = 0;
    uint8_t *source = (uint8_t *)malloc(bytes);
    uint32_t decoded_bytes = 0, consumed = 0, data = 0, stream = 0;
    if (source && texture_read(fd, source, bytes, offset))
        data = software_dds_data(source, bytes, 1, &decoded_bytes, &consumed);
    free(source);
    if (data) {
        uint32_t stream_size = 0x18;
        stream = void_call_guest(0x00878FD0u, 1, &stream_size, 0);
        if (stream) {
            void_call_guest_this(0x004034D0u, stream, 0, NULL);
            void_call_guest_this(0x008C7610u, stream, 1, &decoded_bytes);
            uint32_t target = MEM32(stream + 4);
            if (target) memcpy(GPTR(target), GPTR(data), decoded_bytes);
            else {
                uint32_t destroy = 1;
                void_call_guest_this(0x00403500u, stream, 1, &destroy);
                stream = 0;
            }
        }
        void_gfree(data);
    }
    static int logged;
    if (!stream || !logged++) void_log("[texture] unsupported converted %.4s DDS: %s", (const char *)&header[21],
                                      stream ? "decoded on CPU" : "load failed");
    g_eax = stream;
    return 1;
}
#endif

/* thiscall(CSWTextureData loader), RET. */
void sub_00CC5F50(void)
{
    pending.native = NULL;
#if defined(__ANDROID__)
    uint32_t loader = g_ecx, io = 0, data = 0, bytes = 0, consumed = 0, saved[4];
    if (void_vm_readable(loader, 0x40)) {
        uint32_t stream = MEM32(loader + 0x3C);
        if (stream && void_vm_readable(stream, 0x30)) {
            io = stream + 0x1C;
            memcpy(saved, GPTR(io + 4), sizeof saved);
            if (saved[2] >= saved[0]) data = software_dds(saved[0], saved[2] - saved[0], &bytes, &consumed);
            if (data) {
                MEM32(io + 4) = MEM32(io + 16) = data;
                MEM32(io + 8) = MEM32(io + 12) = data + bytes;
            }
        }
    }
#endif
    sub_00CC5F50_lifted();
#if defined(__ANDROID__)
    if (data) {
        memcpy(GPTR(io + 4), saved, sizeof saved);
        MEM32(io + 16) = saved[0] + consumed;
        void_gfree(data);
    }
#endif
    if (pending.native) {
        static int logged;
        if (logged++ < 20)
            void_log("[texture] software texture %ux%u read from converted data: its CPU image is wrong",
                     pending.width, pending.height);
    }
    pending.native = NULL;
}

/* The pending converted image belongs to a texture of its original format and
 * of its size, or of a power-of-two smaller one (the loader's skipped levels). */
int d3d_native_take(uint32_t width, uint32_t height, uint32_t format, const d3d_native_format **out)
{
    if (!pending.native || format != pending.fourcc) return 0;
    for (uint32_t k = 0; k < 16; ++k) {
        uint32_t w = pending.width >> k ? pending.width >> k : 1, h = pending.height >> k ? pending.height >> k : 1;
        if (w == width && h == height) {
            *out = d3d_native_supported(pending.native) ? pending.native : NULL;
            pending.native = NULL;
            return *out != NULL;
        }
        if (w == 1 && h == 1) break;
    }
    return 0;
}
