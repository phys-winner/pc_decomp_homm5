/* Resource/live-tree rows from dc29; generated header supplies edition geometry.
   Included after test_scale_text_fit's native CML/Layout fixture. */
#include "scenario_rows.h"
static void populate(float height) {
    scenario_setup(height);
    for (unsigned i = 0; i < sizeof scenario_rows / sizeof *scenario_rows; ++i) {
        const fixture_row *r = &scenario_rows[i];
        uint32_t w = 0x30000 + 0x1000 * i, p = 0x40000 + 0x1000 * i;
        window(w, p, r->name, r->x, r->y, r->w, r->h);
        MEM32(w + 0x28) = 0x11000;
        MEM32(p + 0x9C) = r->external ? 2 : 1;
        MEM32(p + 0x94) = r->external ? 2 : 1;
        MEMF(p + 0x88) -= r->external ? 1707 - r->w : truncf((1707 - r->w) * .5f);
        MEMF(p + 0x8C) -= r->external ? 768 - r->h : truncf((768 - r->h) * .5f);
        MEM32(0x6010C + i * 4) = w;
    }
    MEM32(0x110A8) = 0x6010C + 4 * (sizeof scenario_rows / sizeof *scenario_rows);
    /* A button nested in the external menu and a list row nested in MapsPanel. */
    for (unsigned i = 0; i < 2; ++i) {
        uint32_t parent = i ? MAPS_PANEL : MENU_PANEL, w = 0x50000 + 0x1000 * i;
        window(w, 0x55000 + 0x1000 * i, "hit-target", 12, 17, 100, 25);
        MEM32(w + 0x28) = parent;
        MEM32(parent + 0xA4) = 0x61000 + i * 4;
        MEM32(parent + 0xA8) = 0x61004 + i * 4;
        MEM32(0x61000 + i * 4) = w;
    }
    /* Simulate the ordinary fitted layout before the scenario-specific pass. */
    for (uint32_t at = 0x60100; at < MEM32(0x110A8); at += 4) {
        uint32_t w = MEM32(at);
        float native[2], fitted[2], size[2], rect[4] = {0, 0, MEMF(VX), 768};
        assert(scale_scenario_position(w, rect, rect, native, fitted, size));
        float moved[4] = {fitted[0] - native[0], fitted[1] - native[1],
                         MEMF(VX) + fitted[0] - native[0], 768 + fitted[1] - native[1]};
        fixture_layout(w, moved);
    }
}
static void unchanged_title(uint32_t cml, const unsigned char *bytes, int before, float font) {
    assert(MEM32(0x14118) == cml && !memcmp(GPTR(cml), bytes, 0x20));
    assert(refreshes == before); near(last_font, font);
    near(MEMF(0x240A4), 630); near(MEMF(0x240A8), 39);
    near(MEMF(0x1411C), 123.25f); near(MEMF(0x14120), 456.5f);
    near(MEMF(0x14084), .75f); near(MEMF(0x14088), .5f);
}
static void check_body(float delta, const float *original) {
    for (unsigned i = 0; i < sizeof scenario_rows / sizeof *scenario_rows; ++i) {
        uint32_t w = 0x30000 + 0x1000 * i;
        float target = original[i] + delta;
        if (scenario_rows[i].external) target = fminf(target, MEMF(VY) - scenario_rows[i].h);
        near(MEMF(w + 0x68), target);
        assert(target >= 0 && target + scenario_rows[i].h <= MEMF(VY) + .01f);
        if (!scenario_rows[i].external) assert(target + scenario_rows[i].h <= MEMF(0x12068) + 716.01f);
    }
    /* Both drawn and input rectangles, plus cached parents, follow the group. */
    near(MEMF(0x50068), MEMF(MENU_PANEL + 0x68) + 17);
    near(MEMF(0x51068), MEMF(MAPS_PANEL + 0x68) + 17);
    near(MEMF(0x500E0), MEMF(MENU_PANEL + 0x68));
    near(MEMF(0x510E0), MEMF(MAPS_PANEL + 0x68));
}
static void run_geometry(void) {
    for (unsigned pass = 0; pass < 3; ++pass) {
        scale_percent = pass == 1 ? 200 : 100;
        populate(pass == 1 ? 717.757019f : 768);
        unsigned char cml_bytes[0x20]; uint32_t cml = MEM32(0x14118);
        memcpy(cml_bytes, GPTR(cml), sizeof cml_bytes);
        float original[16], size[2], font = last_font;
        int before = refreshes;
        for (unsigned i = 0; i < sizeof scenario_rows / sizeof *scenario_rows; ++i)
            original[i] = MEMF(0x30068 + i * 0x1000);
        scale_scenario_title(0x10000);
        assert(scale_text_extent(0x14000, size));
        unchanged_title(cml, cml_bytes, before, font);
        check_body(pass == 1 ? 29.f : 0.f, original);
        near(MEMF(0x13068), pass == 1 ? 97.f : 93.f);
        near(MEMF(0x14064) + size[0] * .5f, MEMF(0x13064) + 315);
        if (pass == 1) {
            assert(MEMF(0x14068) >= 56 && MEMF(0x14068) + size[1] <= 95.01f);
            near(MEMF(0x12068), 0);
        } else {
            near(MEMF(0x14068), 52.511111f); near(MEMF(0x12068), 4);
        }
        printf("GEOMETRY ui=%d canvas=%.6fx%.6f paper=%.3f frame=%.3f..%.3f title=%.3f..%.3f centre=%.3f menu=%.3f..%.3f extent=%.3fx%.3f\n",
               scale_percent, MEMF(VX), MEMF(VY), MEMF(0x12068), MEMF(0x13068), MEMF(0x13068) + 577,
               MEMF(0x14068), MEMF(0x14068) + size[1], MEMF(0x14064) + size[0] * .5f,
               MEMF(MENU_PANEL + 0x68), MEMF(MENU_PANEL + 0x68) + MENU_HEIGHT, size[0], size[1]);
        unsigned placed = layouts;
        for (unsigned i = 0; i < 64; ++i) scale_scenario_title(0x10000);
        assert(layouts == placed); check_body(pass == 1 ? 29.f : 0.f, original);
        unchanged_title(cml, cml_bytes, before, font);
        /* Text replacement on an already shifted screen cannot shift it again. */
        MEM32(0x14118) = 0x15000; MEM32(0x15000) = 0x14500; fixture_title_build(0x15000);
        scale_scenario_title(0x10000);
        assert(layouts == placed && refreshes == before);
        check_body(pass == 1 ? 29.f : 0.f, original);
        /* Repeated native reanchoring and replacement of CML/placement storage. */
        for (unsigned i = 0; i < 8; ++i) {
            populate(pass == 1 ? 717.757019f : 768);
            MEM32(0x14118) = 0x15000; MEM32(0x15000) = 0x14500; fixture_title_build(0x15000);
            memcpy(GPTR(0x58000), GPTR(0x23000), 0x300); MEM32(0x13140) = 0x58000;
            scale_scenario_title(0x10000); check_body(pass == 1 ? 29.f : 0.f, original);
            near(MEMF(0x13068), pass == 1 ? 97.f : 93.f);
            assert(MEM32(0x14118) == 0x15000);
        }
        if (pass != 1) {
            /* Passing UI100 must also preserve a script's custom body Y. */
            float script_y = MEMF(MAPS_PANEL + 0x68) + 3;
            MEMF(MAPS_PANEL + 0x68) = script_y;
            placed = layouts; scale_scenario_title(0x10000);
            near(MEMF(MAPS_PANEL + 0x68), script_y); assert(layouts == placed);
        }
    }
    /* All intermediate requests, including pre-fit canvases that are not integer pixels. */
    for (int request = 101; request <= 200; ++request) {
        scale_percent = request;
        float height = 76800.f / (request < 107 ? request : 107);
        populate(height);
        float size[2]; scale_scenario_title(0x10000); assert(scale_text_extent(0x14000, size));
        assert(MEMF(0x14068) + size[1] <= MEMF(0x13068) + .01f);
        unsigned placed = layouts; scale_scenario_title(0x10000); assert(layouts == placed);
    }
    /* Bounded failure paths, with no partial body changes. */
    scale_percent = 200; populate(717.757019f);
    float frame_y = MEMF(0x13068); unsigned placed = layouts;
    MEM32(0x110A8) += 1; scale_scenario_title(0x10000);
    assert(layouts == placed); near(MEMF(0x13068), frame_y);
    populate(717.757019f); MEM32(0x14410) = 200;
    scale_scenario_title(0x10000); assert(layouts == placed); near(MEMF(0x13068), frame_y);
    populate(717.757019f); missing = 1; scale_scenario_title(0x10000); missing = 0;
    assert(layouts == placed); near(MEMF(0x13068), frame_y);
    puts("PASS native title/CML/cache/fades; complete body subtrees/hit boxes; UI100 parity; all requested scales; repeated frames/reanchor/reopen; malformed/oversize bounds");
}

static void draw(void) {
    assert(!memcmp(&machine, &draw_input, sizeof machine));
    near(MEMF(0x13068), 97);
    machine.gp[0] = 0x12345678; machine.flags = 0x246; machine.fp[2] = 1.25; g_esp += 8;
    draw_output = machine;
}
int main(void) {
    run_geometry();
    scale_percent = 200; populate(717.757019f);
    MEMF(VX) = 1707; MEMF(VY) = 768;
    for (unsigned i = 0; i < sizeof machine; ++i) ((unsigned char *)&machine)[i] = (unsigned char)(i * 13 + 7);
    draw_input = machine;
    scale_layer owner = {0}; owner.root = 0x100F8; owner.type = SCENARIO;
    scale_draw_in_canvas(draw, 1595.327148f, 717.757019f, 0x10000, &owner, NULL);
    assert(!memcmp(&machine, &draw_output, sizeof machine));
    near(MEMF(VX), 1707); near(MEMF(VY), 768);
    assert(!drawing_layer && !preparing_layer);
    puts("PASS actual draw wrapper: persistent body/input geometry; native GP/flags/FP/RET state; canvas restored");
    return 0;
}
