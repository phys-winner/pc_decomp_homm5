/* The shader library file of this engine (LIB_FILE): Tribes of the East's
 * assets/shaders/h5r_shaderlib.bin of the APK, Heroes V 1.6's and Hammers of
 * Fate 2.1's assets/shaders-<edition>/h5r_shaderlib-<edition>.bin (their exes
 * carry other shader bytecode).
 *
 * tools/build_shaderlib.py writes it on the PC from the pinned H5_Game.exe and
 * tools/build_game_apk.py packs it; GameActivity copies it into the app's files
 * (Assets.shaders) and names the folder through nativeRenderer, and the
 * renderer reads it once, before the device is created; the library is not
 * compiled into libhomm5.so. The file is a header (magic, format, the SHA-256
 * of the exe it came from) and five sections of packed little-endian records;
 * the record layouts are the struct formats in build_shaderlib.py. Every
 * offset and range is checked here, so a damaged or foreign file is refused
 * with a log line, not read past.
 *
 * The normal APK engine has no Direct3D shader translator: what the library
 * lacks (a ps_1_x sampler-type map it was not built for, another exe) is
 * logged with its key and its bytecode is saved beside homm5.log for the
 * library's build; the draw uses the nearest map or is skipped, on OpenGL ES
 * as on Vulkan. Only an engine built with tools/build_android.py
 * --shader-mods (H5R_DEVICE_TRANSLATOR, MojoShader linked in) translates such
 * a shader on the device, and only for OpenGL ES, which compiles GLSL itself. */
#include "h5r_internal.h"
#include "h5r_shaderlib.h"
#ifdef H5R_DEVICE_TRANSLATOR
#include "h5r_translate.h"
#endif
#include <pthread.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/system_properties.h>

/* tools/build_shaderlib.py library_name and tools/build_game_apk.py shader_library_name name the same file. */
#ifdef HOMM5_LEGACY_UI
#define LIB_FILE "h5r_shaderlib-" HOMM5_EDITION ".bin"
#else
#define LIB_FILE "h5r_shaderlib.bin"
#endif
#define LIB_FORMAT 4u

enum { S_SHADERS, S_MAPS, S_TEXT, S_SPV, S_BUILTINS, S_COUNT };
static const uint32_t record_size[S_COUNT] = { 120, 6, 1, 4, 16 };

h5r_lib h5r_shader_library;

static pthread_once_t load_once = PTHREAD_ONCE_INIT;
static int loaded;
static char folder[512];

void h5r_lib_set_folder(const char *path) { snprintf(folder, sizeof folder, "%s", path ? path : ""); }

/* ------------------------------------------------------------ reading */
typedef struct reader { const uint8_t *p; } reader;
static uint8_t r8(reader *r) { return *r->p++; }
static uint16_t r16(reader *r) { uint16_t v = (uint16_t)(r->p[0] | r->p[1] << 8); r->p += 2; return v; }
static uint32_t r32(reader *r) { uint32_t v = (uint32_t)r->p[0] | (uint32_t)r->p[1] << 8 | (uint32_t)r->p[2] << 16 | (uint32_t)r->p[3] << 24; r->p += 4; return v; }
static uint64_t r64(reader *r) { uint64_t lo = r32(r); return lo | (uint64_t)r32(r) << 32; }

typedef struct lib_file {
    const uint8_t *data;
    size_t size;
    uint32_t offset[S_COUNT], count[S_COUNT];
    uint32_t text_size;
    const char *text;
    int bad;
} lib_file;

/* A string of the text pool; NULL for the "none" offset, "" (and bad) when out of range. */
static const char *text_at(lib_file *f, uint32_t at, int allow_none)
{
    if (at == 0xFFFFFFFFu && allow_none) return NULL;
    if (at >= f->text_size) { f->bad = 1; return ""; }
    return f->text + at;
}

static int parse(lib_file *f, h5r_lib *lib)
{
    if (f->size < 48 + 12 * S_COUNT || memcmp(f->data, "H5SHLIB", 8)) { H5R_LOG("shader library: not a library file"); return 0; }
    reader h = { f->data + 8 };
    uint32_t format = r32(&h), sections = r32(&h);
    if (format != LIB_FORMAT || sections != S_COUNT) {
        H5R_LOG("shader library: format %u with %u sections, this build reads format %u", format, sections, LIB_FORMAT);
        return 0;
    }
    char exe[17];
    for (int i = 0; i < 8; ++i) snprintf(exe + 2 * i, 3, "%02x", f->data[16 + i]);
    h.p = f->data + 48;
    for (int s = 0; s < S_COUNT; ++s) {
        uint32_t offset = r32(&h), count = r32(&h), bytes = r32(&h);
        if ((uint64_t)offset + bytes > f->size || (uint64_t)count * record_size[s] != bytes || (offset & 3)) {
            H5R_LOG("shader library: section %d is damaged", s);
            return 0;
        }
        f->offset[s] = offset;
        f->count[s] = count;
    }
    f->text = (const char *)f->data + f->offset[S_TEXT];
    f->text_size = f->count[S_TEXT];
    if (!f->text_size || f->text[f->text_size - 1]) { H5R_LOG("shader library: the text pool is damaged"); return 0; }
    uint32_t words = f->count[S_SPV], maps = f->count[S_MAPS], shaders = f->count[S_SHADERS];

    h5r_lib_shader *sh = (h5r_lib_shader *)calloc(shaders + 1, sizeof *sh);
    reader r = { f->data + f->offset[S_SHADERS] };
    for (uint32_t i = 0; i < shaders; ++i) {
        h5r_lib_shader *s = &sh[i];
        s->hash = r64(&r); s->size = r32(&r); s->variant_types = r32(&r);
        s->pixel = r8(&r); s->major = r8(&r); s->minor = r8(&r); s->writes_fog = r8(&r); s->shadow_pcf = r8(&r);
        s->glsl = r32(&r); s->spv = r32(&r); s->spv_words = r32(&r);
        s->attr_count = r8(&r);
        memcpy(s->attr_usage, r.p, 16); r.p += 16;
        memcpy(s->attr_index, r.p, 16); r.p += 16;
        s->input_mask = r16(&r); s->samplers = r16(&r); s->sampler_types = r32(&r);
        s->ps_colors = r8(&r); s->ps_tex = r8(&r); s->ps_fog = r8(&r);
        s->f_total = r16(&r); s->i_total = r16(&r); s->b_total = r16(&r);
        s->map_first = r16(&r); s->fmap_count = r16(&r); s->imap_count = r16(&r); s->bmap_count = r16(&r);
        s->texbem_count = r8(&r);
        memcpy(s->texbem_stage, r.p, 8); r.p += 8;
        for (int k = 0; k < 8; ++k) s->texbem_dst[k] = r16(&r);
        s->name = text_at(f, r32(&r), 0);
        if (s->glsl >= f->text_size || (uint64_t)s->spv + s->spv_words > words || s->attr_count > 16 || s->texbem_count > 8 ||
            (uint32_t)s->map_first + s->fmap_count + s->imap_count + s->bmap_count > maps) f->bad = 1;
    }
    h5r_lib_map *mp = (h5r_lib_map *)calloc(maps + 1, sizeof *mp);
    r.p = f->data + f->offset[S_MAPS];
    for (uint32_t i = 0; i < maps; ++i) { mp[i].dst = r16(&r); mp[i].reg = r16(&r); mp[i].count = r16(&r); }
    h5r_lib_builtin *bi = (h5r_lib_builtin *)calloc(H5R_BUILTIN_COUNT, sizeof *bi);
    if (f->count[S_BUILTINS] != H5R_BUILTIN_COUNT) f->bad = 1;
    r.p = f->data + f->offset[S_BUILTINS];
    for (uint32_t i = 0; i < f->count[S_BUILTINS] && i < H5R_BUILTIN_COUNT; ++i) {
        bi[i].name = text_at(f, r32(&r), 0);
        bi[i].gles = r32(&r); bi[i].spv = r32(&r); bi[i].spv_words = r32(&r);
        if ((bi[i].gles != 0xFFFFFFFFu && bi[i].gles >= f->text_size) || (uint64_t)bi[i].spv + bi[i].spv_words > words) f->bad = 1;
    }
    if (f->bad) { H5R_LOG("shader library: a record points outside the file"); free(sh); free(mp); free(bi); return 0; }
    lib->shaders = sh; lib->shader_count = shaders;
    lib->maps = mp;
    lib->text = f->text;
    lib->spv = (const uint32_t *)(f->data + f->offset[S_SPV]);
    lib->builtins = bi;
    for (uint32_t i = 0; i < shaders; ++i) {
        sh[i].text = f->text + sh[i].glsl;
        sh[i].maps = mp + sh[i].map_first;
        sh[i].spirv = lib->spv + sh[i].spv;
    }
    H5R_LOG("shader library %s/%s: %u bytes, %u entries, %u bytes of SPIR-V, built from H5_Game.exe %s...",
        folder, LIB_FILE, (unsigned)f->size, shaders, 4u * words, exe);
    return 1;
}

static void load(void)
{
    if (!folder[0]) { H5R_LOG("shader library: no folder (the APK did not install it)"); return; }
    char path[600];
    snprintf(path, sizeof path, "%s/%s", folder, LIB_FILE);
    FILE *in = fopen(path, "rb");
    if (!in) { H5R_LOG("shader library %s is missing", path); return; }
    fseek(in, 0, SEEK_END);
    long size = ftell(in);
    fseek(in, 0, SEEK_SET);
    uint8_t *data = size > 0 ? (uint8_t *)malloc((size_t)size) : NULL;
    if (!data || fread(data, 1, (size_t)size, in) != (size_t)size) {
        fclose(in);
        free(data);
        H5R_LOG("shader library %s cannot be read", path);
        return;
    }
    fclose(in);
    lib_file f;
    memset(&f, 0, sizeof f);
    f.data = data;
    f.size = (size_t)size;
    /* The text pool and the SPIR-V stay in this buffer for the process's lifetime. */
    if (parse(&f, &h5r_shader_library)) loaded = 1;
    else free(data);
}

int h5r_lib_load(void)
{
    pthread_once(&load_once, load);
    return loaded;
}

uint64_t h5r_fnv64(const void *data, uint32_t size)
{
    const uint8_t *p = (const uint8_t *)data;
    uint64_t h = 0xCBF29CE484222325ull;
    for (uint32_t i = 0; i < size; ++i) h = (h ^ p[i]) * 0x100000001B3ull;
    return h;
}

/* ------------------------------------------------- run-time translation */
#ifdef H5R_DEVICE_TRANSLATOR
typedef struct rt_shader {
    h5r_lib_shader lib;                /* first: the entry callers see */
    struct rt_shader *next;
} rt_shader;

static rt_shader *rt_shaders;
static pthread_mutex_t rt_lock = PTHREAD_MUTEX_INITIALIZER;

/* debug.homm5.shaderlib=runtime: translate every game shader on the device
 * (OpenGL ES), as for a variant the library lacks (checks that path). */
static int runtime_only(void)
{
    static int value = -1;
    if (value < 0) {
        char v[92] = "";
        __system_property_get("debug.homm5.shaderlib", v);
        value = !strcmp(v, "runtime");
        if (value) H5R_LOG("debug.homm5.shaderlib=runtime: game shaders are translated on the device");
    }
    return value;
}
#else
static int runtime_only(void) { return 0; }
#endif

/* The library entry of a hash: the exact sampler-type map of a ps_1_x shader. */
static const h5r_lib_shader *library_entry(int pixel, uint64_t h, uint32_t size, uint32_t types, int sm1_ps)
{
    const h5r_lib_shader *list = h5r_shader_library.shaders;
    uint32_t lo = 0, hi = h5r_shader_library.shader_count;
    while (lo < hi) {                                   /* entries are sorted by hash */
        uint32_t mid = (lo + hi) / 2;
        if (list[mid].hash < h) lo = mid + 1; else hi = mid;
    }
    for (uint32_t i = lo; i < h5r_shader_library.shader_count && list[i].hash == h; ++i) {
        const h5r_lib_shader *s = &list[i];
        if (s->size != size || s->pixel != (pixel != 0)) continue;
        if (!sm1_ps || s->variant_types == types) return s;
    }
    return NULL;
}

#ifdef H5R_DEVICE_TRANSLATOR
static rt_shader *runtime_entry(int pixel, const uint8_t *code, uint32_t size, uint64_t h, uint32_t types)
{
    pthread_mutex_lock(&rt_lock);
    for (rt_shader *r = rt_shaders; r; r = r->next)
        if (r->lib.hash == h && r->lib.size == size && r->lib.pixel == (pixel != 0) && r->lib.variant_types == types) {
            pthread_mutex_unlock(&rt_lock);
            return r;
        }
    pthread_mutex_unlock(&rt_lock);
    uint64_t start = h5r_now_ns();
    h5r_translation t;
    char error[512];
    if (!h5r_translate(pixel, code, size, types, &t, error, sizeof error)) {
        H5R_LOG("%s shader %016llx (%u bytes, sampler types %X) cannot be translated: %s", pixel ? "pixel" : "vertex",
            (unsigned long long)h, size, types, error);
        return NULL;
    }
    rt_shader *r = (rt_shader *)calloc(1, sizeof *r);
    h5r_lib_shader *s = &r->lib;
    s->hash = h; s->size = size; s->pixel = (uint8_t)(pixel != 0); s->variant_types = types;
    s->major = (uint8_t)t.major; s->minor = (uint8_t)t.minor; s->writes_fog = (uint8_t)t.writes_fog;
    s->shadow_pcf = (uint8_t)t.shadow_pcf;
    s->attr_count = (uint8_t)t.attribute_count;
    for (int a = 0; a < t.attribute_count; ++a) { s->attr_usage[a] = (uint8_t)t.attributes[a][0]; s->attr_index[a] = (uint8_t)t.attributes[a][1]; }
    s->input_mask = (uint16_t)t.input_mask;
    for (int k = 0; k < t.sampler_count; ++k) {
        int reg = t.samplers[k][0];
        if (reg < 0 || reg >= 16) continue;
        s->samplers |= (uint16_t)(1u << reg);
        s->sampler_types |= (uint32_t)t.samplers[k][1] << (2 * reg);
    }
    s->ps_colors = (uint8_t)t.ps_colors; s->ps_tex = (uint8_t)t.ps_tex; s->ps_fog = (uint8_t)t.ps_fog;
    s->f_total = (uint16_t)t.f_total; s->i_total = (uint16_t)t.i_total; s->b_total = (uint16_t)t.b_total;
    s->fmap_count = (uint16_t)t.map_count[0]; s->imap_count = (uint16_t)t.map_count[1]; s->bmap_count = (uint16_t)t.map_count[2];
    h5r_lib_map *maps = (h5r_lib_map *)calloc((size_t)(t.map_count[0] + t.map_count[1] + t.map_count[2]) + 1, sizeof *maps);
    int n = 0;
    for (int set = 0; set < 3; ++set)
        for (int k = 0; k < t.map_count[set]; ++k, ++n) {
            maps[n].dst = (uint16_t)t.map[set][k][0]; maps[n].reg = (uint16_t)t.map[set][k][1]; maps[n].count = (uint16_t)t.map[set][k][2];
        }
    s->maps = maps;
    s->texbem_count = (uint8_t)t.texbem_count;
    for (int k = 0; k < t.texbem_count; ++k) { s->texbem_stage[k] = (uint8_t)t.texbem[k][0]; s->texbem_dst[k] = (uint16_t)t.texbem[k][1]; }
    s->name = "translated on the device";
    s->text = t.glsl;                  /* kept */
    s->runtime = 1;
    t.glsl = NULL;
    h5r_translation_free(&t);
    pthread_mutex_lock(&rt_lock);
    r->next = rt_shaders;
    rt_shaders = r;
    pthread_mutex_unlock(&rt_lock);
    H5R_LOG("%s shader %016llx (%u.%u, sampler types %X) translated on the device in %.1f ms", pixel ? "pixel" : "vertex",
        (unsigned long long)h, s->major, s->minor, types, (double)(h5r_now_ns() - start) / 1e6);
    return r;
}
#endif

const h5r_lib_shader *h5r_lib_shader_for(int pixel, const uint8_t *code, uint32_t size, uint32_t types, int allow_runtime)
{
    int loaded_lib = h5r_lib_load();
    uint32_t version = size >= 4 ? (uint32_t)code[0] | (uint32_t)code[1] << 8 | (uint32_t)code[2] << 16 | (uint32_t)code[3] << 24 : 0;
    int sm1_ps = pixel && ((version >> 8) & 255u) == 1;
    if (!sm1_ps) types = 0;
    uint64_t h = h5r_fnv64(code, size);
    const h5r_lib_shader *s = loaded_lib && !(allow_runtime && runtime_only()) ? library_entry(pixel, h, size, types, sm1_ps) : NULL;
    if (s) return s;
#ifdef H5R_DEVICE_TRANSLATOR
    if (allow_runtime) {
        rt_shader *r = runtime_entry(pixel, code, size, h, types);
        return r ? &r->lib : NULL;
    }
#endif
    /* A ps_1_x shader created before its textures are bound asks for the all-2D map, which a shader
       sampling a cube map (texm3x3vspec, texm3x3tex) has no entry for: its draws find the map of the
       bound textures (pixel_entry), so only a hash the library lacks entirely is missing. */
    if (sm1_ps && !types && loaded_lib) {
        const h5r_lib_shader *list = h5r_shader_library.shaders;
        for (uint32_t i = 0; i < h5r_shader_library.shader_count; ++i)
            if (list[i].hash == h && list[i].size == size && list[i].pixel) return NULL;
    }
    /* Logged once per hash and map: the line names what config/<edition>.shader-variants.json may add. */
    static struct { uint64_t h; uint32_t types; } missing[64];
    static int missing_count;
    for (int i = 0; i < missing_count; ++i) if (missing[i].h == h && missing[i].types == types) return NULL;
    if (missing_count < 64) { missing[missing_count].h = h; missing[missing_count].types = types; ++missing_count; }
    /* inside the Create*Shader method, [esp] is still the guest's return address */
    H5R_LOG("%s shader %016llx (%u bytes%s%X) is not in the library (returning to %08X)", pixel ? "pixel" : "vertex",
        (unsigned long long)h, size, sm1_ps ? ", ps_1_x sampler types " : ", types ", types,
        void_vm_readable(g_esp, 4) ? MEM32(g_esp) : 0u);
    /* its bytecode beside homm5.log, for the library's build (tools/build_shaderlib.py) */
    char path[600];
    const char *dir = void_data_dir();
    if (dir && snprintf(path, sizeof path, "%s/h5r-missing-%016llx.%s", dir, (unsigned long long)h, pixel ? "pso" : "vso") <
            (int)sizeof path) {
        FILE *out = fopen(path, "wb");
        if (out) { fwrite(code, 1, size, out); fclose(out); }
    }
    return NULL;
}

void h5r_lib_forget_modules(void)
{
    for (uint32_t i = 0; i < h5r_shader_library.shader_count; ++i) {
        ((h5r_lib_shader *)&h5r_shader_library.shaders[i])->backend_module = 0;
        ((h5r_lib_shader *)&h5r_shader_library.shaders[i])->backend_gl = 0;
    }
#ifdef H5R_DEVICE_TRANSLATOR
    pthread_mutex_lock(&rt_lock);
    for (rt_shader *r = rt_shaders; r; r = r->next) { r->lib.backend_module = 0; r->lib.backend_gl = 0; }
    pthread_mutex_unlock(&rt_lock);
#endif
}
