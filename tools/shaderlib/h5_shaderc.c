/* Build-time Direct3D 9 shader translator for the native renderer.
 *
 * tools/build_shaderlib.py runs this host program once per build over every
 * shader of the pinned H5_Game.exe (and the sampler-type variants of its
 * ps_1_x shaders) and packs the result into the APK's shader library. The
 * translation itself is android/render/h5r_translate.c, the same code the
 * OpenGL ES backend runs on the device for a variant the library lacks. This
 * file only writes its results as JSON.
 *
 * Usage: h5_shaderc <list> <out.json>; each list line is
 * "vs|ps <sampler types, hex> <path>". h5_shaderc --ui-filter <out.glsl> writes
 * the interface's texture filters (h5r_ui_filter_glsl) for shaders/ff.frag. */
#include "h5r_translate.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The vendored MojoShader asks the host which Shader Model 1 texture-matrix
 * semantics to emit; every Heroes V engine answers Direct3D 9's (1), as
 * android/host/shader_semantics.c does on the device. */
int void_mojoshader_texm_semantics(void) { return 1; }

static void json_string(FILE *f, const char *s)
{
    fputc('"', f);
    for (; s && *s; ++s) {
        unsigned char c = (unsigned char)*s;
        if (c == '"' || c == '\\') { fputc('\\', f); fputc(c, f); }
        else if (c == '\n') fputs("\\n", f);
        else if (c == '\t') fputs("\\t", f);
        else if (c < 32) fprintf(f, "\\u%04x", c);
        else fputc(c, f);
    }
    fputc('"', f);
}

static int translate(FILE *out, int pixel, unsigned types, const char *path, int first)
{
    FILE *f = fopen(path, "rb");
    if (!f) { fprintf(stderr, "cannot open %s\n", path); return 0; }
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *code = (uint8_t *)malloc((size_t)size + 4);
    if (fread(code, 1, (size_t)size, f) != (size_t)size) { fclose(f); fprintf(stderr, "cannot read %s\n", path); return 0; }
    fclose(f);
    h5r_translation t;
    char error[512];
    if (!first) fputs(",\n", out);
    fputs("{\"path\": ", out); json_string(out, path);
    if (!h5r_translate(pixel, code, (uint32_t)size, types, &t, error, sizeof error)) {
        fputs(", \"error\": ", out); json_string(out, error); fputs("}", out);
        free(code);
        return 1;
    }
    fprintf(out, ", \"pixel\": %d, \"types\": %u, \"major\": %d, \"minor\": %d, \"synthetic_ctab\": %d, \"shadow_pcf\": %d",
        pixel, types, t.major, t.minor, t.synthetic_ctab, t.shadow_pcf);
    fprintf(out, ", \"f_total\": %d, \"i_total\": %d, \"b_total\": %d", t.f_total, t.i_total, t.b_total);
    static const char *const keys[3] = { "fmap", "imap", "bmap" };
    for (int set = 0; set < 3; ++set) {
        fprintf(out, ", \"%s\": [", keys[set]);
        for (int k = 0; k < t.map_count[set]; ++k)
            fprintf(out, "%s[%d, %d, %d]", k ? ", " : "", t.map[set][k][0], t.map[set][k][1], t.map[set][k][2]);
        fputs("]", out);
    }
    fputs(", \"texbem\": [", out);
    for (int k = 0; k < t.texbem_count; ++k) fprintf(out, "%s[%d, %d]", k ? ", " : "", t.texbem[k][0], t.texbem[k][1]);
    fputs("], \"attributes\": [", out);
    for (int a = 0; a < t.attribute_count; ++a) fprintf(out, "%s[%d, %d]", a ? ", " : "", t.attributes[a][0], t.attributes[a][1]);
    fputs("], \"samplers\": [", out);
    for (int k = 0; k < t.sampler_count; ++k) fprintf(out, "%s[%d, %d]", k ? ", " : "", t.samplers[k][0], t.samplers[k][1]);
    fputs("]", out);
    fprintf(out, ", \"ps_colors\": %u, \"ps_tex\": %u, \"ps_fog\": %u", t.ps_colors, t.ps_tex, t.ps_fog);
    fprintf(out, ", \"writes_fog\": %d, \"input_mask\": %u", t.writes_fog, t.input_mask);
    fputs(", \"glsl\": ", out);
    json_string(out, t.glsl);
    fputs("}", out);
    h5r_translation_free(&t);
    free(code);
    return 1;
}

int main(int argc, char **argv)
{
    if (argc != 3) { fprintf(stderr, "usage: h5_shaderc <list> <out.json> | --ui-filter <out.glsl>\n"); return 2; }
    if (!strcmp(argv[1], "--ui-filter")) {
        FILE *f = fopen(argv[2], "wb");
        if (!f) { fprintf(stderr, "cannot write %s\n", argv[2]); return 1; }
        fputs(h5r_ui_filter_glsl(), f);
        fclose(f);
        return 0;
    }
    FILE *list = fopen(argv[1], "r");
    if (!list) { fprintf(stderr, "cannot open %s\n", argv[1]); return 1; }
    FILE *out = fopen(argv[2], "w");
    if (!out) { fprintf(stderr, "cannot write %s\n", argv[2]); return 1; }
    fputs("[\n", out);
    char line[4096];
    int first = 1, ok = 1;
    while (fgets(line, sizeof line, list)) {
        size_t n = strlen(line);
        while (n && (line[n - 1] == '\n' || line[n - 1] == '\r')) line[--n] = 0;
        char stage[4];
        unsigned types = 0;
        int consumed = 0;
        if (sscanf(line, "%3s %x %n", stage, &types, &consumed) != 2 || !consumed) continue;
        if (!translate(out, !strcmp(stage, "ps"), types, line + consumed, first)) ok = 0;
        first = 0;
    }
    fputs("\n]\n", out);
    fclose(out);
    fclose(list);
    return ok ? 0 : 1;
}
