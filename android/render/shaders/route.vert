// Combat route overlay of the native renderers: the shader of the Direct3D 9
// layer's d3d9_combat_route.inc over the presented frame. Every item is a quad
// of four corners in pixels of the fitted image (h5r_route.c makes them, 32 a
// batch); xform maps those pixels to the window's clip space (the aspect fit,
// GL's row order or Vulkan's pre-rotation, by the backend).
precision highp float;
precision highp int;

layout(std140, binding = 0) uniform H5R_ROUTE {
    vec4 corners[128];
    vec4 metrics[32];
    vec4 target;
    vec4 style;
    vec4 tint;
    vec4 xform[2];
};

layout(location = 0) out highp vec2 position;
layout(location = 1) out highp vec2 uv;
layout(location = 2) flat out highp vec2 segment;

#ifdef VULKAN
#define H5R_VERTEX gl_VertexIndex
#else
#define H5R_VERTEX gl_VertexID
#endif

void main() {
    const int order[6] = int[6](0, 1, 3, 3, 1, 2);
    int item = H5R_VERTEX / 6;
    int corner = order[H5R_VERTEX % 6];
    position = corners[item * 4 + corner].xy;
    segment = metrics[item].xy;
    uv = vec2(corner == 1 || corner == 2 ? 1.0 : 0.0, corner >= 2 ? 1.0 : 0.0);
    vec3 p = vec3(position, 1.0);
    gl_Position = vec4(dot(xform[0].xyz, p), dot(xform[1].xyz, p), 0.0, 1.0);
}
