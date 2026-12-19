#include "host.h"
#include "input.h"
#include "touch.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

/* CameraPos and projection calls are the original H5 engine's interfaces. */
static uint32_t camera_scratch;
static void_fn original_edge_scroll;

static uint32_t camera_method(uint32_t object, uint32_t offset)
{
    if (!void_vm_readable(object, 4)) return 0;
    uint32_t table = MEM32(object);
    if (!void_vm_readable(table, offset + 4)) return 0;
    uint32_t method = MEM32(table + offset);
    return void_dispatch_find(method) ? method : 0;
}

static int camera_town_owner(uint32_t screen, uint32_t root, uint32_t controller)
{
    if (!void_vm_readable(screen, 0x479) || MEM32(screen) != 0x00E2A64Cu ||
        MEM32(screen + 0xA0) != root || MEM32(screen + 0x220) != controller ||
        MEM8(screen + 0x29C) || MEM8(screen + 0x478)) return 0;
    uint32_t pending = MEM32(screen + 0x14C);
    if (!void_vm_readable(pending, 4) || MEM32(pending) != pending ||
        !void_vm_readable(0x00FE719Cu, 4) ||
        !void_vm_readable(MEM32(0x00FE719Cu), 12) ||
        !void_dispatch_find(0x008385A0u) || !void_dispatch_find(0x00D119FCu)) return 0;
    uint32_t top = void_call_guest(0x008385A0u, 0, NULL, 1);
    if (!void_vm_readable(top, 8)) return 0;
    uint32_t table = MEM32(top + 4);
    if (!void_vm_readable(table, 8)) return 0;
    uint32_t base = top + 4 + MEM32(table + 4);
    if (!void_vm_readable(base, 4)) return 0;
    const uint32_t args[] = {base, 0, 0x00F272C0u, 0x00F323A8u, 0};
    return void_call_guest(0x00D119FCu, 5, args, 0) == screen;
}

static int camera_town_prepare(uint32_t screen)
{
    if (!void_vm_writable(screen, 0x479)) return 0;
    uint32_t root = MEM32(screen + 0xA0), controller = MEM32(screen + 0x220);
    if (!void_vm_readable(root, 4) || !camera_town_owner(screen, root, controller) ||
        !void_dispatch_find(0x00614200u) || !void_dispatch_find(0x006146C0u)) return 0;
    /* Original Town input interrupts the animated flyup before accepting manual motion. */
    if ((void_call_guest_this(0x00614200u, screen, 0, NULL) & 0xFFu) ||
        !camera_town_owner(screen, root, controller) ||
        (void_call_guest_this(0x006146C0u, screen, 0, NULL) & 0xFFu) ||
        !camera_town_owner(screen, root, controller)) return 0;
    if (!MEM32(screen + 0x294)) {
        if (!camera_method(controller, 0x90) || !void_dispatch_find(0x00618170u)) return 0;
        void_call_guest_this(0x00618170u, screen, 0, NULL);
        if (!camera_town_owner(screen, root, controller) || !MEM32(screen + 0x294)) return 0;
    }
    return 1;
}

static void camera_store(uint32_t address, float value)
{
    memcpy(GPTR(address), &value, sizeof value);
}

static int camera_plane_point(uint32_t screen, float x, float y, float height,
                              float result[2])
{
    uint32_t raw = camera_scratch + 0x6E0, point = camera_scratch + 0x6F0;
    uint32_t direction = camera_scratch + 0x700, origin = camera_scratch + 0x710;
    camera_store(raw, x); camera_store(raw + 4, y);
    uint32_t logical = void_call_guest_this(0x00B29220u, raw, 0, NULL);
    if (!void_vm_readable(logical, 8)) return 0;
    memcpy(GPTR(point), GPTR(logical), 8);
    uint32_t args[3] = {camera_scratch, 0, 0};
    memcpy(&args[1], &height, sizeof height);
    g_edx = point;
    void_call_guest_this(0x00671310u, screen, 2, args);
    args[0] = camera_scratch + 0x14;
    args[1] = camera_scratch + 0x0C;
    args[2] = camera_scratch + 0x04;
    g_edx = origin;
    void_call_guest_this(0x00CF6B20u, direction, 3, args);
    float ray[3], eye[3];
    memcpy(ray, GPTR(direction), sizeof ray);
    memcpy(eye, GPTR(origin), sizeof eye);
    for (int i = 0; i < 3; ++i)
        if (!isfinite(ray[i]) || !isfinite(eye[i])) return 0;
    if (fabsf(ray[2]) < 0.00001f) return 0;
    float distance = (height - eye[2]) / ray[2];
    if (!isfinite(distance) || distance <= 0) return 0;
    result[0] = eye[0] + distance * ray[0];
    result[1] = eye[1] + distance * ray[1];
    return isfinite(result[0]) && isfinite(result[1]);
}

int void_touch_camera(uint32_t screen, int kind, float x, float y,
                      float dx, float dy, float scale, float rotation)
{
    if (!isfinite(x) || !isfinite(y) || !isfinite(dx) || !isfinite(dy) ||
        !isfinite(scale) || !isfinite(rotation) || scale <= 0 || kind < 0 || kind > 2) return 0;
    /* The options' camera sensitivity scales turning and zooming; a pan keeps
       the ground under the fingers. */
    float sensitivity = void_port_camera_sensitivity();
    if (sensitivity != 1.0f) {
        rotation *= sensitivity;
        scale = powf(scale, sensitivity);
        if (!isfinite(rotation) || !isfinite(scale) || scale <= 0) return 0;
    }
    int town = kind == 2;
    uint32_t table = town ? 0x00E2A64Cu : kind == 1 ? 0x00E1DA84u : 0x00E230E4u;
    uint32_t operator_offset = town ? 0x374u : kind == 1 ? 0x3B8u : 0x5E4u;
    if (!void_vm_readable(screen, operator_offset + 4) ||
        MEM32(screen) != table) return 0;
    if (town && ((dx == 0 && scale == 1 && rotation == 0) || !camera_town_prepare(screen))) return 0;
    uint32_t camera = MEM32(screen + 0xA4), hand = MEM32(screen + operator_offset);
    if (!void_vm_readable(hand, town ? 0x178u : 0x14Cu)) return 0;
    if (town && (MEM32(hand) != 0x00E449BCu || MEM32(hand + 0x144) != camera)) return 0;
    uint32_t get = camera_method(camera, 0x54), set = camera_method(hand, 0x50);
    uint32_t unfollow = town ? 0 : camera_method(hand, 0x5C);
    if (!get || !set || (!town && !unfollow)) return 0;
    uint32_t source = void_call_guest_this(get, camera, 0, NULL);
    if (!void_vm_readable(source, 40)) return 0;
    float position[10];
    memcpy(position, GPTR(source), sizeof position);
    for (int i = 0; i < 10; ++i) if (!isfinite(position[i])) return 0;
    if (position[0] <= 0) return 0;
    if (!camera_scratch) camera_scratch = void_galloc(0x800);
    if (!camera_scratch) return 0;
    float before[2], after[2], old_rod = position[0], old_yaw = position[2];
    int anchored = !town && (dx != 0 || dy != 0 || scale != 1 || rotation != 0);
    if (anchored) {
        if (!camera_plane_point(screen, x - dx, y - dy, position[9], before) ||
            !camera_plane_point(screen, x, y, position[9], after)) return 0;
    }
    const float turn = 6.2831853071795864769f;
    if (town && dx != 0) {
        int width, height;
        void_input_screen_size(&width, &height);
        if (width <= 0 || height <= 0) return 0;
        rotation += turn * (dx / (float)width) * sensitivity;
        if (!isfinite(rotation)) return 0;
    }
    if (rotation != 0)
        position[2] = remainderf(remainderf(position[2], turn) - remainderf(rotation, turn), turn);
    float rod_limits[2];
    /* The town operator stores its camera at +144, and rod bounds in settings. */
    memcpy(rod_limits, GPTR(hand + (town ? 0x68u : 0x144u)), sizeof rod_limits);
    if (!isfinite(rod_limits[0]) || !isfinite(rod_limits[1]) ||
        rod_limits[0] > rod_limits[1] || rod_limits[1] <= 0) return 0;
    position[0] = fminf(rod_limits[1], fmaxf(fmaxf(0.0001f, rod_limits[0]), position[0] / scale));
    if (anchored) {
        /* Native yaw orbits +Z (7CD4F0); dolly scales plane intersections about the anchor. */
        float yaw = remainderf(position[2] - old_yaw, turn), ratio = position[0] / old_rod;
        float c = cosf(yaw), s = sinf(yaw), ax = after[0] - position[7], ay = after[1] - position[8];
        position[7] = before[0] - ratio * (c * ax - s * ay);
        position[8] = before[1] - ratio * (s * ax + c * ay);
    }
    if (!isfinite(position[0]) || position[0] <= 0 ||
        !isfinite(position[7]) || !isfinite(position[8])) return 0;
    uint32_t args[2] = {camera_scratch + 0x6B0, 1};
    memcpy(GPTR(args[0]), position, sizeof position);
    if (town) {
        void_call_guest_this(set, hand, 2, args);
        return 1;
    }
    uint32_t bounds[3] = {camera_scratch + 0x720, args[0], hand + 0x144};
    void_call_guest_this(0x007D4720u, hand, 3, bounds);
    g_esi = bounds[0]; g_edi = args[0];
    void_call_guest(0x007D46B0u, 0, NULL, 1);
    memcpy(position, GPTR(args[0]), sizeof position);
    for (int i = 0; i < 10; ++i) if (!isfinite(position[i])) return 0;
    /* Release the engine's follow target, as its existing manual view actions do. */
    uint32_t none[2] = {0, 0};
    void_call_guest_this(unfollow, hand, 2, none);
    void_call_guest_this(set, hand, 2, args);
    return 1;
}

/* The operator and camera of a screen: the shared preamble of the setters. */
static int camera_parts(uint32_t screen, int kind, uint32_t *camera_out, uint32_t *hand_out, uint32_t *get_out,
                        uint32_t *set_out, uint32_t *unfollow_out)
{
    int town = kind == 2;
    uint32_t table = town ? 0x00E2A64Cu : kind == 1 ? 0x00E1DA84u : 0x00E230E4u;
    uint32_t operator_offset = town ? 0x374u : kind == 1 ? 0x3B8u : 0x5E4u;
    if (kind < 0 || kind > 2 || !void_vm_readable(screen, operator_offset + 4) || MEM32(screen) != table) return 0;
    uint32_t camera = MEM32(screen + 0xA4), hand = MEM32(screen + operator_offset);
    if (!void_vm_readable(hand, town ? 0x178u : 0x14Cu)) return 0;
    if (town && (MEM32(hand) != 0x00E449BCu || MEM32(hand + 0x144) != camera)) return 0;
    uint32_t get = camera_method(camera, 0x54), set = camera_method(hand, 0x50);
    uint32_t unfollow = town ? 0 : camera_method(hand, 0x5C);
    if (!get || !set || (!town && !unfollow)) return 0;
    *camera_out = camera; *hand_out = hand; *get_out = get; *set_out = set; *unfollow_out = unfollow;
    return 1;
}

int void_touch_camera_pose(uint32_t screen, int kind, float pose[10], int set_pose, int immediate)
{
    uint32_t camera, hand, get, set, unfollow;
    if (!camera_parts(screen, kind, &camera, &hand, &get, &set, &unfollow)) return 0;
    if (!set_pose) {
        uint32_t source = void_call_guest_this(get, camera, 0, NULL);
        if (!void_vm_readable(source, 40)) return 0;
        memcpy(pose, GPTR(source), 40);
        for (int i = 0; i < 10; ++i) if (!isfinite(pose[i])) return 0;
        return pose[0] > 0;
    }
    for (int i = 0; i < 10; ++i) if (!isfinite(pose[i])) return 0;
    if (!camera_scratch) camera_scratch = void_galloc(0x800);
    if (!camera_scratch) return 0;
    uint32_t args[2] = {camera_scratch + 0x6B0, immediate ? 1u : 0u};
    memcpy(GPTR(args[0]), pose, 40);
    if (unfollow) {
        uint32_t none[2] = {0, 0};
        void_call_guest_this(unfollow, hand, 2, none);
    }
    void_call_guest_this(set, hand, 2, args);
    return 1;
}

int void_touch_town_interrupt(uint32_t screen)
{
    return void_vm_readable(screen, 0x298) && !MEM32(screen + 0x294) && camera_town_prepare(screen);
}

int void_touch_town_camera_home(uint32_t screen)
{
    if (!camera_town_prepare(screen) || !void_vm_readable(screen + 0x3A0, 40)) return 0;
    /* The native town manual initializer keeps its original CameraPos here. */
    float pose[10];
    memcpy(pose, GPTR(screen + 0x3A0), sizeof pose);
    if (!isfinite(pose[0]) || pose[0] <= 0) return 0;
    return void_touch_camera_pose(screen, 2, pose, 1, 1);
}

/* Use the original placement cells, including empty cells and their terrain heights. */
enum { DEPLOY_ZONE_AXIS_LIMIT = 64, DEPLOY_ZONE_POINTS = 1024 };
static struct {
    uint32_t screen, placement, combat;
    int32_t bounds[4];
    unsigned valid, count;
    float points[DEPLOY_ZONE_POINTS][3];
} deployment_zone;

static void deployment_zone_reset(void) { deployment_zone.valid = 0; }

static int deployment_zone_prepare(uint32_t screen)
{
    if (!void_vm_readable(screen, 0x48C) || MEM32(screen) != 0x00E1DA84u ||
        MEM32(screen + 0x2E0) != 0x1000u) goto invalid;
    uint32_t placement = MEM32(screen + 0x488);
    if (!void_vm_readable(placement, 160) || MEM32(placement) != 0x00E202DCu) goto invalid;
    uint32_t army = MEM32(placement + 0x24);
    if (!void_vm_readable(army, 12) || MEM32(army) != 0x00E17BCCu) goto invalid;
    uint32_t combat = MEM32(army + 8);
    if (!void_vm_readable(combat, 4) || MEM32(combat) != 0x00E79D3Cu ||
        MEM32(screen + 0x2A0) != combat || MEM32(placement + 104) != combat) goto invalid;
    int32_t bounds[4];
    memcpy(bounds, GPTR(placement + 136), sizeof bounds);
    if (bounds[0] < 0 || bounds[1] < 0 || bounds[2] < bounds[0] || bounds[3] < bounds[1] ||
        bounds[2] >= DEPLOY_ZONE_AXIS_LIMIT || bounds[3] >= DEPLOY_ZONE_AXIS_LIMIT) goto invalid;
    if ((uint64_t)(bounds[2] - bounds[0] + 1) * (uint64_t)(bounds[3] - bounds[1] + 1) > DEPLOY_ZONE_POINTS / 4u)
        goto invalid;
    if (deployment_zone.valid && deployment_zone.screen == screen && deployment_zone.placement == placement &&
        deployment_zone.combat == combat && !memcmp(deployment_zone.bounds, bounds, sizeof bounds)) return 1;
    deployment_zone.valid = 0;
    uint32_t dimensions = camera_method(combat, 0x44), cell_position = camera_method(combat, 0x6C);
    if (!dimensions || !cell_position) return 0;
    void_regs saved;
    void_regs_save(&saved);
    int ok = 0;
    if (!camera_scratch) camera_scratch = void_galloc(0x800);
    if (!camera_scratch || !void_vm_writable(camera_scratch + 0x780, 0x28)) goto restore;
    uint32_t cell = camera_scratch + 0x780, output = camera_scratch + 0x790, dims = camera_scratch + 0x7A0;
    MEM32(dims) = MEM32(dims + 4) = 0;
    uint32_t dimension_args[2] = {dims, dims + 4};
    void_call_guest_this(dimensions, combat, 2, dimension_args);
    uint32_t width = MEM32(dims), height = MEM32(dims + 4);
    if (!width || !height || width > DEPLOY_ZONE_AXIS_LIMIT || height > DEPLOY_ZONE_AXIS_LIMIT ||
        (uint32_t)bounds[2] >= width || (uint32_t)bounds[3] >= height) goto restore;
    unsigned count = 0;
    uint32_t cell_args[2] = {output, cell};
    for (int32_t x = bounds[0]; x <= bounds[2]; ++x) {
        for (int32_t y = bounds[1]; y <= bounds[3]; ++y) {
            if (count + 4 > DEPLOY_ZONE_POINTS) goto restore;
            MEM32(cell) = (uint32_t)x; MEM32(cell + 4) = (uint32_t)y;
            if (void_call_guest_this(cell_position, combat, 2, cell_args) != output) goto restore;
            float center[3]; memcpy(center, GPTR(output), sizeof center);
            for (unsigned i = 0; i < 3; ++i) if (!isfinite(center[i])) goto restore;
            /* Original standard grid quad (55BB60): XY +/-1.09, local Z +0.05. */
            for (unsigned dx = 0; dx < 2; ++dx) for (unsigned dy = 0; dy < 2; ++dy) {
                deployment_zone.points[count][0] = center[0] + (dx ? 1.09f : -1.09f);
                deployment_zone.points[count][1] = center[1] + (dy ? 1.09f : -1.09f);
                deployment_zone.points[count++][2] = center[2] + .05f;
            }
        }
    }
    if (!count) goto restore;
    deployment_zone.screen = screen; deployment_zone.placement = placement; deployment_zone.combat = combat;
    memcpy(deployment_zone.bounds, bounds, sizeof bounds);
    deployment_zone.count = count; deployment_zone.valid = 1; ok = 1;
restore:
    void_regs_load(&saved);
    return ok;
invalid:
    deployment_zone_reset();
    return 0;
}

/* Matrix is the current combined entry in 7CD0C0's transform context, captured
 * by the projection override with the applied vertical center difference.
 * Width/height below are the UI canvas used for pixel coordinates. */
static int deployment_zone_bounds(uint32_t screen, const float matrix[16],
        float width, float height, float applied_center, float *top, float *bottom)
{
    if (!matrix || !top || !bottom || !isfinite(width) || !isfinite(height) ||
        width <= 0 || height <= 0 || !isfinite(applied_center)) return 0;
    for (unsigned i = 0; i < 16; ++i) if (!isfinite(matrix[i])) return 0;
    if (!deployment_zone_prepare(screen)) return 0;
    float lo = INFINITY, hi = -INFINITY;
    for (unsigned i = 0; i < deployment_zone.count; ++i) {
        const float *p = deployment_zone.points[i];
        float w = matrix[12]*p[0] + matrix[13]*p[1] + matrix[14]*p[2] + matrix[15];
        if (!isfinite(w) || w <= 0) return 0;
        float y = matrix[4]*p[0] + matrix[5]*p[1] + matrix[6]*p[2] + matrix[7];
        y = .5f * (1 - y / w) * height - applied_center * height * .5f;
        if (!isfinite(y)) return 0;
        lo = fminf(lo, y); hi = fmaxf(hi, y);
    }
    if (!(hi > lo)) return 0;
    *top = lo; *bottom = hi;
    return 1;
}

static struct { uint32_t screen, camera; float matrix[16]; int valid; } combat_projection;
static struct {
    uint32_t generation, screen, actor;
    unsigned count, path_count, quads, arrows;
    float points[COMBAT_ROUTE_WORLD_POINTS][3];
} combat_route;

/* Original cell coordinates also place the heroes outside the grid. */
static int combat_unit_world(uint32_t arena, uint32_t unit, float output[3])
{
    uint32_t position = camera_method(unit, 0x40), size_method = camera_method(unit, 0x44);
    uint32_t cell_position = camera_method(arena, 0x6C);
    if (!position || !size_method || !cell_position) return 0;
    if (!camera_scratch) camera_scratch = void_galloc(0x800);
    if (!camera_scratch || !void_vm_writable(camera_scratch + 0x780, 0x20)) return 0;
    uint32_t cell = camera_scratch + 0x780, world = cell + 16;
    if (void_call_guest_this(position, unit, 1, &cell) != cell) return 0;
    int x = (int32_t)MEM32(cell), y = (int32_t)MEM32(cell + 4);
    unsigned size = void_call_guest_this(size_method, unit, 0, NULL);
    if (!size || size > 2 || x < -8 || y < -8 || x >= 64 || y >= 64) return 0;
    const uint32_t args[] = {world, cell};
    for (unsigned i = 0; i < 2; ++i) {
        MEM32(cell) = (uint32_t)(x - (i ? (int)size - 1 : 0));
        MEM32(cell + 4) = (uint32_t)(y - (i ? (int)size - 1 : 0));
        if (void_call_guest_this(cell_position, arena, 2, args) != world) return 0;
        float point[3]; memcpy(point, GPTR(world), sizeof point);
        for (unsigned axis = 0; axis < 3; ++axis) {
            if (!isfinite(point[axis])) return 0;
            if (!i) output[axis] = point[axis] * .5f;
            else output[axis] += point[axis] * .5f;
        }
    }
    output[2] += .12f;
    return 1;
}

/* Capture the original movement vector on the game thread; the render worker projects it. */
unsigned void_touch_combat_route(uint32_t screen, uint32_t actor, int x, int y,
        uint32_t generation, int returning, uint32_t action, uint32_t target, float output[COMBAT_ROUTE_FLOATS])
{
    if (!generation || !combat_projection.valid || combat_projection.screen != screen ||
        !void_vm_readable(screen, 0x364) || MEM32(screen + 0xA4) != combat_projection.camera) return 0;
    if (combat_route.generation != generation || combat_route.screen != screen || combat_route.actor != actor) {
        combat_route.count = 0;
        combat_route.path_count = combat_route.quads = combat_route.arrows = 0;
        uint32_t arena = MEM32(screen + 0x2A0);
        if (action == 2 || action == 3) {
            uint32_t command = MEM32(screen + 0x33C);
            if (!void_vm_readable(command, 0x20) || MEM32(command) != 0x00E8DFE4u ||
                MEM32(command + 0x10) != actor) return 0;
            uint32_t begin = MEM32(command + 0x14), end = MEM32(command + 0x18), capacity = MEM32(command + 0x1C);
            if (!begin || end < begin || capacity < end || (end - begin) % 12 ||
                (capacity - begin) % 12 || end - begin < 12 || end - begin > COMBAT_ROUTE_MAX_POINTS * 12 ||
                !void_vm_readable(begin, end - begin)) return 0;
            unsigned path_count = (end - begin) / 12;
            memcpy(combat_route.points, GPTR(begin), end - begin);
            for (unsigned i = 0; i < path_count; ++i) for (unsigned axis = 0; axis < 3; ++axis)
                if (!isfinite(combat_route.points[i][axis])) return 0;
            uint32_t size_method = camera_method(actor, 0x44), cell_position = camera_method(arena, 0x6C);
            if (!size_method || !cell_position) return 0;
            unsigned size = void_call_guest_this(size_method, actor, 0, NULL);
            if (!size || size > 2 || x < (int)size - 1 || y < (int)size - 1 || x >= 64 || y >= 64) return 0;
            if (!camera_scratch) camera_scratch = void_galloc(0x800);
            if (!camera_scratch || !void_vm_writable(camera_scratch + 0x780, 0x20)) return 0;
            uint32_t cell = camera_scratch + 0x780, world = cell + 16;
            const uint32_t args[] = {world, cell};
            unsigned count = path_count;
            float anchor[3] = {0}, center_xy[2] = {0};
            for (unsigned dx = 0; dx < size; ++dx) for (unsigned dy = 0; dy < size; ++dy) {
                MEM32(cell) = (uint32_t)(x - (int)dx);
                MEM32(cell + 4) = (uint32_t)(y - (int)dy);
                if (void_call_guest_this(cell_position, arena, 2, args) != world) return 0;
                float center[3]; memcpy(center, GPTR(world), sizeof center);
                for (unsigned axis = 0; axis < 3; ++axis) if (!isfinite(center[axis])) return 0;
                if (!dx && !dy) memcpy(anchor, center, sizeof anchor);
                for (unsigned axis = 0; axis < 2; ++axis) center_xy[axis] += center[axis] / (float)(size * size);
                static const float corners[4][2] = {{-1.09f,-1.09f},{1.09f,-1.09f},{1.09f,1.09f},{-1.09f,1.09f}};
                for (unsigned corner = 0; corner < 4; ++corner) {
                    combat_route.points[count][0] = center[0] + corners[corner][0];
                    combat_route.points[count][1] = center[1] + corners[corner][1];
                    combat_route.points[count++][2] = center[2] + .05f;
                }
            }
            if (void_verbose) {
                uint32_t position = camera_method(actor, 0x40), flying = camera_method(actor, 0x190);
                int sx = -1, sy = -1, flight = -1;
                if (position && void_call_guest_this(position, actor, 1, &cell) == cell) {
                    sx = (int32_t)MEM32(cell); sy = (int32_t)MEM32(cell + 4);
                }
                if (flying) flight = (int)(void_call_guest_this(flying, actor, 0, NULL) & 0xFFu);
                char detail[1536]; unsigned used = 0, shown = 0, limit = path_count < 32 ? path_count : 32;
                detail[0] = 0;
                for (unsigned i = 0; i < limit; ++i) {
                    const float *p = combat_route.points[i];
                    int written = snprintf(detail + used, sizeof detail - used, "%s(%.3f,%.3f,%.3f)",
                                           i ? ";" : "", p[0], p[1], p[2]);
                    if (written < 0 || (unsigned)written >= sizeof detail - used) { detail[used] = 0; break; }
                    used += (unsigned)written; ++shown;
                }
                const float *last = combat_route.points[path_count - 1];
                VLOG("[touch] combat-route actor=%08X command=%08X revision=%u source=%d,%d destination=%d,%d flying=%d points=%u shown=%u last=(%.3f,%.3f,%.3f) ground=(%.3f,%.3f,%.3f) delta_z=%.3f path=%s",
                     actor, command, generation, sx, sy, x, y, flight, path_count, shown,
                     last[0], last[1], last[2], anchor[0], anchor[1], anchor[2], last[2] - anchor[2], detail);
            }
            /* Large creatures use the far cell as their anchor; draw through their footprint's centre. */
            for (unsigned i = 0; i < path_count; ++i) {
                for (unsigned axis = 0; axis < 2; ++axis) combat_route.points[i][axis] += center_xy[axis] - anchor[axis];
                combat_route.points[i][2] += .08f;
            }
            combat_route.count = count;
            combat_route.path_count = path_count;
            combat_route.quads = size * size;
        }
        if (action != 2 && target && target != actor) {
            unsigned start = combat_route.count;
            float *origin = combat_route.points[start];
            int valid = 1;
            if (combat_route.path_count) memcpy(origin, combat_route.points[combat_route.path_count - 1], 3*sizeof(float));
            else valid = combat_unit_world(arena, actor, origin);
            uint32_t targets[COMBAT_ROUTE_MAX_TARGETS] = {target};
            unsigned targets_count = 1;
            /* The original forecast already lists every melee victim, including hydra/cerberus attacks. */
            if (action == 3) {
                uint32_t begin = MEM32(screen + 0x358), end = MEM32(screen + 0x35C), capacity = MEM32(screen + 0x360);
                if (begin && end >= begin && capacity >= end && !((end - begin) % 4) &&
                    end - begin <= COMBAT_ROUTE_MAX_TARGETS*4 && void_vm_readable(begin, end - begin)) {
                    for (uint32_t at = begin; at < end && targets_count < COMBAT_ROUTE_MAX_TARGETS; at += 4) {
                        uint32_t unit = MEM32(at);
                        unsigned i = 0;
                        while (i < targets_count && targets[i] != unit) ++i;
                        if (unit && unit != actor && i == targets_count) targets[targets_count++] = unit;
                    }
                }
            }
            for (unsigned i = 0; valid && i < targets_count; ++i) {
                if (combat_unit_world(arena, targets[i], combat_route.points[start + 1 + combat_route.arrows]))
                    ++combat_route.arrows;
            }
            if (combat_route.arrows) combat_route.count += 1 + combat_route.arrows;
        }
        combat_route.screen = screen; combat_route.actor = actor;
        combat_route.generation = generation;
        if (void_verbose && action != 2)
            VLOG("[touch] combat-preview action=%u target=%08X path=%u arrows=%u", action, target, combat_route.path_count, combat_route.arrows);
    }
    for (unsigned i = 0; i < 16; ++i) if (!isfinite(combat_projection.matrix[i])) return 0;
    output[0] = combat_route.path_count ? (returning ? 2.0f : 1.0f) : 0.0f;
    output[1] = (float)combat_route.path_count;
    output[2] = (float)combat_route.quads;
    output[3] = (float)combat_route.arrows;
    memcpy(output + 4, combat_projection.matrix, 16 * sizeof(float));
    memcpy(output + 20, combat_route.points, 3 * combat_route.count * sizeof(float));
    return combat_route.count ? 20 + 3 * combat_route.count : 0;
}

static struct {
    uint32_t camera, screen, phase;
    float height, ratio, centre;
    float width, hud_top, rendered_hud, rendered_centre, rendered_ratio;
    unsigned held, grid_fitted, transitioning, presented, label_pending;
    float label_target;
    float correction_budget, ratio_budget;
    unsigned stage;
    float idle_rod, idle_pitch, idle_fov;
    unsigned fitted;
    unsigned duel, duel_ready, duel_turning;
    uint32_t native_state, duel_army;
    float duel_pose[10], duel_target, duel_from, duel_yaw;
    float duel_hud, duel_height, duel_width;
    unsigned duel_rendered;
    uint64_t duel_wait;
} framing;
static void_fn original_projection;
static int combat_modal;
static int combat_render_hud;

int void_touch_duel_entry_pending(uint32_t camera)
{
    return framing.camera == camera && framing.duel && framing.phase != 3 &&
           !framing.presented && !(framing.native_state & 0x188) && !combat_modal;
}

static uint32_t camera_interface_screen(uint32_t interface)
{
    if (!void_vm_readable(interface, 8)) return 0;
    uint32_t table = MEM32(interface + 4);
    if (!void_vm_readable(table, 8)) return 0;
    uint32_t base = interface + 4 + MEM32(table + 4);
    if (!void_vm_readable(base, 4)) return 0;
    const uint32_t args[] = {base, 0, 0x00F272C0u, 0x00F323A8u, 0};
    return void_call_guest(0x00D119FCu, 5, args, 0);
}

/* A readable screen can outlive its interface. Retain the lens only while its
   owner is still in the live stack and still owns the same camera. */
static int combat_frame_live(uint32_t *foreground)
{
    *foreground = 0;
#ifdef HOMM5_LEGACY_UI
    uint32_t camera_link = framing.screen + 0x9Cu;
#else
    uint32_t camera_link = framing.screen + 0xA4u;
#endif
    if (!framing.camera || framing.phase == 3 ||
        !void_vm_readable(framing.screen, 4) || MEM32(framing.screen) != 0x00E1DA84u ||
        !void_vm_readable(camera_link, 4) || MEM32(camera_link) != framing.camera ||
        !void_vm_readable(framing.camera, 0x98) || MEM32(framing.camera) != 0x00E44224u ||
        !void_vm_readable(0x00FE719Cu, 4) ||
        !void_dispatch_find(0x008385A0u) || !void_dispatch_find(0x00D119FCu)) return 0;
    uint32_t head = MEM32(0x00FE719Cu);
    if (!void_vm_readable(head, 12)) return 0;
    void_regs saved;
    void_regs_save(&saved);
    uint32_t top = void_call_guest(0x008385A0u, 0, NULL, 1);
    *foreground = camera_interface_screen(top);
    int live = 0;
    uint32_t node = MEM32(head);
    for (unsigned count = 0; node != head && count < 64; ++count) {
        if (!void_vm_readable(node, 12)) break;
        uint32_t interface = MEM32(node + 8);
        uint32_t screen = interface == top ? *foreground : camera_interface_screen(interface);
        if (screen == framing.screen) { live = 1; break; }
        node = MEM32(node);
    }
    void_regs_load(&saved);
    return live;
}

/* 8385A0's list stores primary interface pointers at node +8. CDuelInterface
   +10 owns CDuelGame, NOT CCombat: its update (827E80) passes that game as
   this to 8274E0, which reads the game's CCombat at +10. Both links are +10
   in all three engines. Match the combat as well as the interface class. */
static int duel_camera_info(uint32_t screen, uint32_t *hand)
{
    if (!void_vm_readable(screen, 0x3BC)) return 0;
    uint32_t combat = MEM32(screen + 0x2A0);
    if (!combat || !void_vm_readable(0x00FE719Cu, 4)) return 0;
    uint32_t head = MEM32(0x00FE719Cu);
    if (!void_vm_readable(head, 12)) return 0;
    uint32_t node = MEM32(head);
    for (unsigned count = 0; node != head && count < 64; ++count) {
        if (!void_vm_readable(node, 12)) return 0;
        uint32_t iface = MEM32(node + 8);
        uint32_t game = void_vm_readable(iface, 0x14) && MEM32(iface) == 0x00E48A8Cu ?
            MEM32(iface + 0x10) : 0;
        if (void_vm_readable(game, 0x14) && MEM32(game + 0x10) == combat) {
            *hand = MEM32(screen + 0x3B8);
            return 1;
        }
        node = MEM32(node);
    }
    return 0;
}

/* 7D4CE0 stores the destination CameraPos at +118; 7D4EE0 interpolates
   toward it. Measure that destination, never the moving camera or labels.
   A side is identified by its army, so a manual pan/zoom cannot refit it. */
static int duel_camera_fit(uint32_t camera, uint32_t output)
{
    uint32_t hand = 0;
    if (!framing.duel || !framing.phase || framing.hud_top >= framing.height ||
        !duel_camera_info(framing.screen, &hand) ||
        !void_vm_readable(hand, 0x140) || MEM32(hand) != 0x00E4493Cu ||
        !deployment_zone_prepare(framing.screen)) return 0;
    uint32_t army = MEM32(deployment_zone.placement + 0x24);
    float pose[10]; memcpy(pose, GPTR(hand + 0x118), sizeof pose);
    if (framing.duel_ready && framing.duel_army == army &&
        framing.duel_hud == framing.hud_top && framing.duel_height == framing.height &&
        framing.duel_width == framing.width &&
        /* Initialization can replace the destination before its first draw.
           Once visible, manual camera destinations must not refit the army. */
        (framing.presented || !memcmp(pose, framing.duel_pose, sizeof pose))) return 1;
    for (unsigned i = 0; i < 10; ++i) if (!isfinite(pose[i])) return 0;
    if (pose[0] <= 0 || pose[4] <= 0 || pose[4] >= 180) return 0;
    void_regs entry;
    void_regs_save(&entry);
    float native[10]; memcpy(native, GPTR(camera + 0x70), sizeof native);
    float centre = MEMF(camera + 0x60);
    memcpy(GPTR(camera + 0x70), pose, sizeof pose);
    MEMF(camera + 0x60) = centre;
    uint32_t viewport = ARG(1);
    if (void_vm_readable(viewport, 8)) {
        float w = MEMF(viewport), h = MEMF(viewport + 4);
        if (isfinite(w) && isfinite(h) && h > 0 && w / h > 1366.0f / 768.0f)
            MEMF(camera + 0x80) = (float)(atan(tan(pose[4] * 0.008726646259971648) *
                w / h * (768.0 / 1366.0)) * 114.59155902616465);
    }
    original_projection();
    float top = 0, bottom = 0;
    int ok = MEM32(output + 0x400) == 2 &&
        deployment_zone_bounds(framing.screen, (const float *)GPTR(output + 0x100),
            framing.width, framing.height, 0, &top, &bottom);
    memcpy(GPTR(camera + 0x70), native, sizeof native);
    MEMF(camera + 0x60) = centre;
    void_regs_load(&entry);
    if (!ok) return 0;
    framing.duel_from = framing.centre;
    framing.duel_yaw = native[2];
    framing.duel_turning = framing.presented &&
        fabsf(remainderf(pose[2] - native[2], 6.283185307179586f)) > .00001f;
    framing.duel_target = fminf(0, 2 * (framing.hud_top - framing.height * .015f - bottom) / framing.height);
    memcpy(framing.duel_pose, pose, sizeof pose);
    framing.duel_army = army;
    framing.duel_hud = framing.hud_top;
    framing.duel_height = framing.height; framing.duel_width = framing.width;
    framing.duel_ready = framing.fitted = framing.grid_fitted = 1;
    framing.label_pending = 0;
    VLOG("[touch] duel-fit army=%08X cells=%u hud=%.1f bottom=%.1f centre=%.4f entry=%u",
         army, deployment_zone.count / 4, framing.hud_top, bottom, framing.duel_target, !framing.presented);
    return 1;
}

static void duel_camera_centre(uint32_t camera)
{
    float distance = fabsf(remainderf(framing.duel_pose[2] - framing.duel_yaw, 6.283185307179586f));
    float remaining = fabsf(remainderf(framing.duel_pose[2] - MEMF(camera + 0x78), 6.283185307179586f));
    /* At a half-turn either direction approaches the same fitted endpoint.
       Allow the operator's destination jitter before latching the side. */
    float t = !framing.duel_turning || distance < .00001f || remaining <= .005f ? 1 :
        fmaxf(0, 1 - remaining / distance);
    if (t >= 1) framing.duel_turning = 0;
    framing.centre = framing.duel_from + t * (framing.duel_target - framing.duel_from);
    framing.ratio = 1;
}

static int duel_camera_arrived(void)
{
    if (!framing.duel_ready || !void_vm_readable(framing.camera + 0x70, 40)) return 0;
    const float tolerance[10] = {.02f, .0001f, .0001f, .0001f, .02f, .0001f, .02f, .02f, .02f, .02f};
    for (unsigned i = 0; i < 10; ++i) {
        float delta = MEMF(framing.camera + 0x70 + 4*i) - framing.duel_pose[i];
        /* A fitted yaw-only entrance can be shown while it rotates. */
        if (!isfinite(delta) || (i != 2 && fabsf(delta) > tolerance[i])) return 0;
    }
    return 1;
}

/* Snapshot the actual temporary projection values before restoring the native
 * camera. Emit at the Present gate, not on each render/picking projection. */
static struct {
    uint32_t screen, phase;
    uint64_t until;
    unsigned presents, valid;
    float rod, pitch, anchor[3];
    float native_centre, applied_centre, shift, ratio, yaw, fov, last_yaw;
} camera_diag;

static void camera_diag_present(unsigned held)
{
    if (!void_verbose || !camera_diag.valid || !framing.camera || framing.phase == 3) return;
    uint64_t now = void_monotonic_ns();
    if (camera_diag.screen != framing.screen || camera_diag.phase != framing.phase ||
        fabsf(camera_diag.yaw - camera_diag.last_yaw) > .0001f) {
        camera_diag.screen = framing.screen;
        camera_diag.phase = framing.phase;
        camera_diag.until = now + 3000000000ull;
    }
    camera_diag.last_yaw = camera_diag.yaw;
    if (now <= camera_diag.until)
        VLOG("[touch] camera-present n=%u ns=%llu phase=%u held=%u native=%.6f centre=%.6f shift=%.6f ratio=%.6f yaw=%.6f fov=%.6f",
             ++camera_diag.presents, (unsigned long long)now, framing.phase, held,
             camera_diag.native_centre, camera_diag.applied_centre, camera_diag.shift,
             camera_diag.ratio, camera_diag.yaw, camera_diag.fov);
    camera_diag.valid = 0;
}

/* Sample the last projection of this camera at the combined Present gate. */
static unsigned battle_sample;
void void_touch_battle_trace(int held)
{
    static unsigned counts[4];
    unsigned sample = battle_sample;
    battle_sample = 0;
    if (!void_verbose || !framing.camera || framing.phase == 3) return;
    unsigned *count = &counts[2 * !!combat_modal + !!framing.phase];
    if (*count >= 1536) return;
    ++*count;
    void_log("[battle-view] ns=%llu camera=%08X screen=%08X phase=%u state=%X modal=%d hold=%d sample=%u "
             "canvas=%.1f battleH=%.1f hud=%.1f transition=%u fit=%.5f/%.5f "
             "native=%.5f applied=%.5f ratio=%.5f fov=%.4f yaw=%.5f rod=%.4f pitch=%.5f xyz=%.4f,%.4f,%.4f",
             (unsigned long long)void_monotonic_ns(), framing.camera, framing.screen, framing.phase,
             framing.native_state, combat_modal, held, sample, MEMF(0x00F74BE4u), framing.height,
             framing.hud_top, framing.transitioning, framing.centre, framing.ratio,
             camera_diag.native_centre, camera_diag.applied_centre, camera_diag.ratio,
             camera_diag.fov, camera_diag.yaw, camera_diag.rod, camera_diag.pitch,
             camera_diag.anchor[0], camera_diag.anchor[1], camera_diag.anchor[2]);
}

static int combat_hud_projection(uint32_t camera)
{
    if (framing.phase == 3 || !void_vm_readable(framing.screen, 0x2E4)) return 0;
    uint32_t state = MEM32(framing.screen + 0x2E0);
    if (framing.transitioning) return 1;
    return state == 0x1000 || (state & 0x188) ||
        (framing.idle_rod > 0 && fabsf(MEMF(camera + 0x70) - framing.idle_rod) < .05f &&
         fabsf(MEMF(camera + 0x74) - framing.idle_pitch) < .005f &&
         fabsf(MEMF(camera + 0x80) - framing.idle_fov) < .05f);
}

static void camera_projection(void)
{
    /* A modal uses its own UI canvas. Its background keeps the battle's lens,
       and must not spend fitting budgets or restart a deployment/duel fit. */
    if (combat_modal) {
        uint32_t foreground;
        if (!combat_frame_live(&foreground)) {
            framing.camera = 0;
            combat_modal = 0;
        }
    }
    if (g_ecx && g_ecx == framing.camera) {
        framing.duel_rendered = 0;
        battle_sample = 0;
    }
    uint32_t camera = g_ecx;
    if (camera != framing.camera || !framing.stage ||
        !void_vm_readable(framing.screen, 0xA8) ||
        MEM32(framing.screen) != (framing.phase == 3 ? 0x00E230E4u : 0x00E1DA84u) ||
        MEM32(framing.screen + 0xA4) != camera ||
        /* A dialog fitted to its own canvas (settings, spellbook) changes the current
           virtual height while the enlarged adventure HUD stays: keep the map framing. */
        (framing.phase != 3 && !combat_modal && MEMF(0x00F74BE4u) != framing.height) ||
        !void_vm_writable(camera, 0x98)) {
        if (void_verbose && camera && camera == framing.camera && void_vm_readable(camera, 0x98)) {
            battle_sample = 2;
            camera_diag.native_centre = camera_diag.applied_centre = MEMF(camera + 0x60);
            camera_diag.ratio = 1;
            camera_diag.rod = MEMF(camera + 0x70);
            camera_diag.pitch = MEMF(camera + 0x74);
            camera_diag.yaw = MEMF(camera + 0x78);
            camera_diag.fov = MEMF(camera + 0x80);
            memcpy(camera_diag.anchor, GPTR(camera + 0x8C), sizeof camera_diag.anchor);
        }
        original_projection();
        return;
    }
    /* The deployment controller resets its target every frame. Apply the view
       correction only while building the shared render/picking projection. */
    float rod = MEMF(camera + 0x70), centre = MEMF(camera + 0x60);
    uint32_t output = ARG(0), viewport = ARG(1);
    int duel = framing.duel && framing.phase && (combat_modal ? framing.duel_ready :
        (void_vm_writable(output, 0x404) && duel_camera_fit(camera, output)));
    if (duel && !combat_modal) {
        duel_camera_centre(camera);
    }
    int hud = combat_modal ? combat_render_hud :
        (framing.height < 768 || duel) && combat_hud_projection(camera);
    if (!combat_modal) combat_render_hud = hud;
    if (framing.height < 768 || duel) {
        if (framing.phase == 3) MEMF(camera + 0x60) = centre + framing.centre;
        else if (hud) MEMF(camera + 0x60) = centre / framing.ratio + framing.centre;
    }
    /* Preserve the supplied PC 16:9 framing (native canvas1366x768), including attack close-ups. */
    int entry_pose = duel && !framing.presented && duel_camera_arrived();
    float fov = MEMF(camera + 0x80);
    if (framing.phase != 3 && void_vm_readable(viewport, 8)) {
        float w = MEMF(viewport), h = MEMF(viewport + 4);
        entry_pose = entry_pose && isfinite(w) && isfinite(h) && w > 0 && h > 0;
        if (isfinite(w) && isfinite(h) && w > 0 && h > 0 && fov > 0 && fov < 180 &&
            (w / h > 1366.0f / 768.0f || (hud && framing.ratio != 1))) {
            double tangent = tan(fov * 0.008726646259971648);
            if (w / h > 1366.0f / 768.0f) tangent *= w / h * (768.0 / 1366.0);
            if (hud) tangent *= framing.ratio;
            MEMF(camera + 0x80) = (float)(atan(tangent) * 114.59155902616465);
        }
    } else entry_pose = 0;
    float applied_centre = MEMF(camera + 0x60) - centre;
    /* Measure the CURRENT view, then rebuild the same context before any draw/pick.
       7CD0C0 resets the context to perspective and appends the view (depth 2).
       Replaying it is bounded to one extra call and preserves its ret 8 ABI. */
    int fit_deployment = !combat_modal && !framing.duel && hud && framing.phase && framing.phase != 3 &&
        framing.hud_top < framing.height && void_vm_writable(output, 0x404) &&
        deployment_zone_prepare(framing.screen);
    void_regs entry;
    if (fit_deployment) void_regs_save(&entry);
    original_projection();
    if (fit_deployment && MEM32(output + 0x400) == 2) {
        float top, bottom;
        if (deployment_zone_bounds(framing.screen, (const float *)GPTR(output + 0x100),
                framing.width, framing.height, applied_centre, &top, &bottom)) {
            float target = fminf(0, 2 * (framing.hud_top - framing.height * .015f - bottom) / framing.height);
            int first = !framing.fitted;
            framing.fitted = 1;
            /* Fit at once only before any battlefield view was presented.
               Otherwise the first formation is a live transition too. Share
               one slew budget across every render/picking projection. */
            framing.label_pending = 0;
            float delta = target - framing.centre;
            if (framing.grid_fitted || framing.presented)
                delta = fminf(framing.correction_budget, fmaxf(-framing.correction_budget, delta));
            framing.correction_budget = fmaxf(0, framing.correction_budget - fabsf(delta));
            framing.grid_fitted = 1;
            if (fabsf(delta) > .00001f) {
                framing.centre += delta;
                MEMF(camera + 0x60) = centre / framing.ratio + framing.centre;
                void_regs_load(&entry);
                original_projection();
            }
            if (first) VLOG("[touch] deployment-fit current-view phase=%u cells=%u hud=%.1f bottom=%.1f centre=%.4f",
                            framing.phase, deployment_zone.count / 4, framing.hud_top, bottom, framing.centre);
        }
    }
    if (!combat_modal && hud && void_vm_readable(output, 0x404) && MEM32(output + 0x400) == 2) {
        framing.duel_rendered = entry_pose;
        framing.rendered_hud = framing.hud_top;
        framing.rendered_centre = framing.centre;
        framing.rendered_ratio = framing.ratio;
    }
    combat_projection.valid = 0;
    if (framing.phase != 3 && void_vm_readable(output, 0x404) && MEM32(output + 0x400) == 2) {
        if (void_verbose) {
            battle_sample = 1;
            camera_diag.rod = rod;
            camera_diag.pitch = MEMF(camera + 0x74);
            memcpy(camera_diag.anchor, GPTR(camera + 0x8C), sizeof camera_diag.anchor);
            camera_diag.native_centre = centre;
            camera_diag.applied_centre = MEMF(camera + 0x60);
            camera_diag.shift = camera_diag.applied_centre - centre;
            camera_diag.ratio = hud ? framing.ratio : 1;
            camera_diag.yaw = MEMF(camera + 0x78);
            camera_diag.fov = MEMF(camera + 0x80);
            camera_diag.valid = 1;
        }
        memcpy(combat_projection.matrix, GPTR(output + 0x100), sizeof combat_projection.matrix);
        combat_projection.camera = camera; combat_projection.screen = framing.screen;
        combat_projection.valid = 1;
    }
    MEMF(camera + 0x70) = rod;
    MEMF(camera + 0x60) = centre;
    MEMF(camera + 0x80) = fov;
}

void void_touch_adventure_frame(uint32_t screen, float height, float top, float bottom)
{
    /* The 100% canvas (a requested 100% or a fitted screen) has no enlarged HUD to frame. */
    if (framing.phase == 3 && framing.screen == screen && isfinite(height) && height >= 768) {
        framing.stage = 0;
        framing.camera = 0;
        return;
    }
    if (!void_vm_readable(screen, 0xA8) || MEM32(screen) != 0x00E230E4u ||
        !isfinite(height) || height <= 0 || height >= 768 ||
        !isfinite(top) || !isfinite(bottom) || top < 0 || bottom > height ||
        bottom - top < height * .2f) return;
    uint32_t camera = MEM32(screen + 0xA4);
    if (!void_vm_readable(camera, 0x98) || MEM32(camera) != 0x00E44224u) return;
    if (!original_projection) {
        original_projection = void_dispatch_find(0x007CD0C0u);
        if (!original_projection) return;
        void_dispatch_add(0x007CD0C0u, camera_projection);
    }
    /* Keep native follow/pan targets, but put their centre in the unobscured map. */
    combat_modal = 0;
    framing.camera = camera; framing.screen = screen; framing.phase = 3;
    framing.height = height; framing.ratio = 1;
    framing.centre = (top + bottom) / height - 1;
    framing.stage = 2;
}

/* Overview, deployment and attack operators retain their original distance and aim. */
void void_touch_combat_frame(uint32_t screen, float width, float height, float hud_top, float top, float bottom)
{
    if (!screen) {
        combat_projection.valid = 0;
        uint32_t foreground;
        if (combat_frame_live(&foreground)) {
            /* Also called for a modal attached to the combat root itself. */
            combat_modal = 1;
            static unsigned logs;
            if (combat_modal && logs < 8) {
                ++logs;
                void_log("[frame-keep] screen=%08X battle=%08X camera=%08X",
                         foreground, framing.screen, framing.camera);
            }
            return;
        }
        combat_modal = 0;
        /* Adventure framing also survives a foreground dialog. */
        if (framing.phase != 3) framing.camera = 0;
        deployment_zone_reset();
        return;
    }
    if (combat_modal) {
        uint32_t foreground;
        int live = combat_frame_live(&foreground);
        if (live && foreground != framing.screen) return;
        combat_modal = 0;
        if (!live) framing.camera = 0;
    }
    if (!void_vm_readable(screen, 0x3BC) || MEM32(screen) != 0x00E1DA84u ||
        !isfinite(width) || !isfinite(height) || height <= 0 ||
        !isfinite(hud_top) || hud_top < height * .35f || hud_top > height ||
        !isfinite(top) || !isfinite(bottom) || bottom < top) return;
    uint32_t camera = MEM32(screen + 0xA4);
    if (!void_vm_readable(camera, 0x98) || MEM32(camera) != 0x00E44224u) return;
    if (!original_projection) {
        original_projection = void_dispatch_find(0x007CD0C0u);
        if (!original_projection) return;
        void_dispatch_add(0x007CD0C0u, camera_projection);
    }
    uint32_t state = MEM32(screen + 0x2E0);
    uint32_t phase = state == 0x1000 ? (MEMF(camera + 0x78) < 0 ? 1u : 2u) : 0u;
    if (framing.camera != camera || framing.screen != screen || framing.phase == 3) {
        combat_render_hud = 0;
        framing.ratio = 1;
        framing.centre = 0;
        framing.fitted = framing.grid_fitted = framing.transitioning = 0;
        framing.presented = framing.label_pending = 0;
        framing.correction_budget = framing.ratio_budget = .02f;
        framing.idle_rod = 0;
        framing.duel_ready = framing.duel_army = framing.duel_rendered = 0;
        framing.duel_wait = 0;
        battle_sample = 0;
        framing.hud_top = height; framing.rendered_hud = 0; framing.held = 0;
        deployment_zone_reset();
    }
    uint32_t hand = 0;
    framing.duel = duel_camera_info(screen, &hand);
    framing.native_state = state;
    if (framing.height != height) {
        /* Battle HUD fitting changes UI200's canvas to UI168 at battle start.
           Centre and ratio are normalized projection corrections: keep them
           across that resize, and invalidate only the canvas measurements. */
        framing.fitted = 0;
        framing.duel_rendered = 0;
        /* Resizing the HUD must not restart the ten-second entry deadline. */
        framing.hud_top = height; framing.rendered_hud = 0; framing.held = 0;
        /* A fit pump may visit several canvases before Present. Its resize
           must not refill the per-Present correction budgets. */
        if (height >= 768) {
            framing.ratio = 1; framing.centre = 0;
            framing.grid_fitted = framing.transitioning = 0;
        }
    }
    /* The native operator animates its yaw/rod at battle start. Keep the
       projection correction alive while it moves; dropping the HUD predicate
       for these intermediate poses would discard the entire applied shift. */
    if (framing.phase && framing.phase != 3 && !phase && framing.grid_fitted)
        framing.transitioning = 1;
    /* Before a deployment view has ever been fitted, its initial projection
       still starts from the native lens. A live fitted view is retained. */
    if (phase && !framing.phase && !framing.grid_fitted && !framing.presented) {
        framing.ratio = 1;
        framing.centre = 0;
    }
    /* A yaw crossing zero is part of the engine animation, not a new lens.
       Retain the current shift while the new side's current view is fitted. */
    if (framing.phase != phase) { framing.fitted = 0; framing.label_pending = 0; }
    if (!phase) { deployment_zone_reset(); framing.label_pending = 0; }
    framing.camera = camera; framing.screen = screen; framing.phase = phase;
    framing.height = height; framing.width = width;
    /* The early arm call supplies height as a sentinel: retain a measured HUD. */
    if (hud_top < height) framing.hud_top = hud_top;
    if (state == 0x1000 || (state & 0x188)) {
        framing.idle_rod = MEMF(camera + 0x70);
        framing.idle_pitch = MEMF(camera + 0x74);
        framing.idle_fov = MEMF(camera + 0x80);
    }
    if (height < 768 && hud_top < height &&
        (state == 0x1000 || (state & 0x188) || framing.transitioning)) {
        if (!phase) {
            /* Map the original unobscured viewport to the enlarged HUD, keeping its top fixed. */
            float ratio = fmaxf(1, (1 - (height - hud_top) / 768) * height / hud_top);
            float centre = 1 / ratio - 1;
            if (framing.grid_fitted || framing.presented) {
                /* Keep the fitted deployment lens at battle start. Layout can
                   visit several times before Present: spend each budget once. */
                float dr = fminf(framing.ratio_budget, fmaxf(-framing.ratio_budget, ratio - framing.ratio));
                float dc = fminf(framing.correction_budget, fmaxf(-framing.correction_budget, centre - framing.centre));
                framing.ratio += dr; framing.centre += dc;
                framing.ratio_budget = fmaxf(0, framing.ratio_budget - fabsf(dr));
                framing.correction_budget = fmaxf(0, framing.correction_budget - fabsf(dc));
                int native_idle = (state & 0x188) ||
                    (framing.idle_rod > 0 && fabsf(MEMF(camera + 0x70) - framing.idle_rod) < .05f &&
                     fabsf(MEMF(camera + 0x74) - framing.idle_pitch) < .005f &&
                     fabsf(MEMF(camera + 0x80) - framing.idle_fov) < .05f);
                if (native_idle && fabsf(framing.ratio - ratio) < .00001f &&
                    fabsf(framing.centre - centre) < .00001f) framing.transitioning = 0;
            } else {
                framing.ratio = ratio;
                framing.centre = centre;
            }
        } else if (!framing.duel && !framing.fitted && bottom > top && top >= 0 && bottom <= height &&
                   !deployment_zone_prepare(screen)) {
            /* No grid yet: capture the first labels once, without feedback.
               The shared budget below moves toward this fixed target until
               current-view grid fitting becomes available. */
            framing.label_target = fminf(0, 2 * (hud_top - height * .015f - bottom) / height);
            framing.label_pending = 1;
            framing.fitted = 1;
            VLOG("[touch] deployment-fit labels phase=%u hud=%.1f bottom=%.1f target=%.4f",
                 phase, hud_top, bottom, framing.label_target);
        }
    }
    if (phase) {
        float dr = 1 - framing.ratio;
        if (framing.presented) dr = fminf(framing.ratio_budget, fmaxf(-framing.ratio_budget, dr));
        framing.ratio += dr;
        framing.ratio_budget = fmaxf(0, framing.ratio_budget - fabsf(dr));
        if (framing.label_pending) {
            float dc = framing.label_target - framing.centre;
            if (framing.grid_fitted || framing.presented)
                dc = fminf(framing.correction_budget, fmaxf(-framing.correction_budget, dc));
            framing.centre += dc;
            framing.correction_budget = fmaxf(0, framing.correction_budget - fabsf(dc));
            if (fabsf(framing.centre - framing.label_target) < .00001f) framing.label_pending = 0;
        }
    }
    framing.stage = 2;

}

/* A late HUD measurement cannot repair draws already queued this frame.
   Duels wait for the fitted render and native non-yaw geometry at entry.
   Other battles keep the three-present limit; side changes are never held. */
int void_touch_combat_unfitted(int ui_held)
{
    unsigned duel_rendered = framing.duel_rendered;
    framing.duel_rendered = 0;
    if (ui_held) return 1;
    if (combat_modal) return 0;
    if (!framing.camera || framing.phase == 3) return 0;
    if (void_touch_duel_entry_pending(framing.camera)) {
        int ready = duel_rendered && framing.hud_top < framing.height &&
            framing.rendered_hud == framing.hud_top &&
            framing.rendered_centre == framing.centre && framing.rendered_ratio == 1;
        camera_diag_present(!ready);
        if (!ready) {
            /* Invalid fit geometry must not keep the loading picture forever. */
            uint64_t now = void_monotonic_ns();
            if (!framing.duel_wait) framing.duel_wait = now;
            if (now - framing.duel_wait < 10000000000ull) return 1;
            void_log("[touch] duel entry framing not ready after 10 s; presenting");
        }
        framing.presented = 1;
        framing.held = 3;
        return 0;
    }
    if (framing.height >= 768) { framing.presented = 1; return 0; }
    /* At most 1% of canvas height per present, independent of pick-call count. */
    framing.correction_budget = framing.ratio_budget = .02f;
    if (framing.held >= 3) {
        framing.presented = 1;
        camera_diag_present(0);
        return 0;
    }
    int ready = framing.hud_top < framing.height && framing.rendered_hud == framing.hud_top &&
                framing.rendered_centre == framing.centre && framing.rendered_ratio == framing.ratio &&
                (!framing.phase || framing.fitted);
    camera_diag_present(!ready);
    if (ready) { framing.held = 3; framing.presented = 1; return 0; }
    ++framing.held;
    VLOG("[touch] deployment-fit hold=%u/3 hud=%.1f rendered=%.1f fitted=%u",
         framing.held, framing.hud_top, framing.rendered_hud, framing.fitted);
    return 1;
}

/* Two fingers moved up together tilt the view toward the horizon, within the
 * adventure camera mode's own pitch limits (0x0058A5E0: the mode's
 * {rod, rod, pitch, pitch, yaw, yaw} hard limits; combat uses its operator's
 * pitch bounds, and town keeps its range). */
int void_touch_camera_tilt(uint32_t screen, int kind, float dy)
{
    if (!isfinite(dy) || dy == 0) return 0;
    /* The town's pending UI, modal and busy checks gate tilting as they gate pan and zoom. */
    if (kind == 2 && !camera_town_prepare(screen)) return 0;
    float pose[10];
    if (!void_touch_camera_pose(screen, kind, pose, 0, 0)) return 0;
    int width, height;
    void_input_screen_size(&width, &height);
    if (height <= 0) return 0;
    float low = -1.5f, high = -0.05f;
    if (kind == 1) {
        uint32_t hand = MEM32(screen + 0x3B8);
        if (void_vm_readable(hand + 0x14C, 8)) {
            float a = MEMF(hand + 0x14C), b = MEMF(hand + 0x150);
            if (isfinite(a) && isfinite(b) && a < b && a > -1.6f && b < 0) { low = a; high = b; }
        }
    }
    if (kind == 0 && void_dispatch_find(0x0058A5E0u)) {
        uint32_t limits = void_call_guest_this(0x0058A5E0u, 1000, 0, NULL);
        if (void_vm_readable(limits, 24)) {
            float a = MEMF(limits + 8), b = MEMF(limits + 12);
            if (isfinite(a) && isfinite(b) && a < b && a > -1.6f && b < 1.6f) { low = a; high = b; }
            static int logged;
            if (!logged++) VLOG("[touch] adventure pitch limits %.3f..%.3f (rod %.1f..%.1f)", a, b,
                                MEMF(limits), MEMF(limits + 4));
        }
    }
    float pitch = pose[1] - dy / (float)height * 1.2f * void_port_camera_sensitivity();
    pitch = fminf(high, fmaxf(low, pitch));
    if (!isfinite(pitch) || pitch == pose[1]) return 0;
    pose[1] = pitch;
    return void_touch_camera_pose(screen, kind, pose, 1, 1);
}

static void touch_edge_scroll(void)
{
    if (!void_touch_active_mode()) {
        original_edge_scroll();
        return;
    }
    uint32_t output = ARG(0);
    if (!void_vm_writable(output, 8)) void_lift_trap(0x00835E50u, "touch edge-scroll output");
    MEM32(output) = MEM32(output + 4) = 0;
    g_eax = output;
    g_esp += 12;
}

void void_touch_camera_init(void)
{
    if (original_edge_scroll) return;
    original_edge_scroll = void_dispatch_find(0x00835E50u);
    if (original_edge_scroll) void_dispatch_add(0x00835E50u, touch_edge_scroll);
}
