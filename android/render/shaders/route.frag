// Combat route overlay (route.vert): style.x > 0 target arrows, metrics.x < 0
// the footprint outline (corners 0-3 of the batch's only item), else the dashed
// path; the colours and shapes of android/host/d3d9_combat_route.inc.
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

layout(location = 0) in highp vec2 position;
layout(location = 1) in highp vec2 uv;
layout(location = 2) flat in highp vec2 segment;
layout(location = 0) out highp vec4 color;

float edge(vec2 a, vec2 b) {
    vec2 d = b - a;
    return abs(d.x * (position.y - a.y) - d.y * (position.x - a.x)) / max(length(d), 0.001);
}

void main() {
    if (style.x > 0.0) {
        float head = min(segment.x * 0.45, 14.0 * style.w), base = segment.x - head;
        vec2 p = vec2(uv.x * segment.x, (uv.y - 0.5) * 2.0 * segment.y);
        float shaft = min(min(p.x, base + head * 0.68 - p.x), segment.y * 0.32 - abs(p.y));
        float tip = min(p.x - base, (head * (segment.y - abs(p.y)) - segment.y * (p.x - base)) / length(vec2(head, segment.y)));
        float d = max(shaft, tip), aa = max(fwidth(d), 0.5), border = 0.65 * style.w;
        color = vec4(mix(vec3(0.055, 0.035, 0.012), tint.rgb, smoothstep(border - aa * 0.5, border + aa * 0.5, d)),
                     tint.a * smoothstep(-aa * 0.5, aa * 0.5, d));
    } else if (segment.x < 0.0) {
        float d = min(min(edge(corners[0].xy, corners[1].xy), edge(corners[1].xy, corners[2].xy)),
                      min(edge(corners[2].xy, corners[3].xy), edge(corners[3].xy, corners[0].xy)));
        color = mix(vec4(0.451, 0.780, 0.698, 0.141), tint, 1.0 - smoothstep(style.w, style.w + 1.0, d));
    } else {
        float p = mod(segment.y + uv.x * segment.x - style.y, 15.0 * style.w);
        float a = smoothstep(0.0, 0.75, p) * (1.0 - smoothstep(8.0 * style.w - 0.75, 8.0 * style.w, p));
        a *= 1.0 - smoothstep(style.z - 0.75, style.z, abs(uv.y - 0.5) * 2.0 * style.z);
        color = vec4(tint.rgb, tint.a * a);
    }
    color.a *= target.z;
}
