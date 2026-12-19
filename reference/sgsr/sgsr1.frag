// Copyright (c) 2025, Qualcomm Innovation Center, Inc. All rights reserved.
// SPDX-License-Identifier: BSD-3-Clause
// SGSR 1 mobile RGBA path, adapted for the port's opaque scene before UI composition.
float fastLanczos2(float x)
{
    float wA = x - 4.0;
    float wB = x * wA - wA;
    wA *= wA;
    return wB * wA;
}
vec2 weightY(float dx, float dy, float c, float invDeviation)
{
    float x = (dx * dx + dy * dy) * 0.55 + clamp(abs(c) * invDeviation, 0.0, 1.0);
    float w = fastLanczos2(x);
    return vec2(w, w * c);
}

void main()
{
    vec2 uv = gl_FragCoord.xy / target;
    vec2 size = vec2(textureSize(image, 0));
    vec2 texel = 1.0 / size;
    color = vec4(textureLod(image, uv, 0.0).rgb, 1.0);

    vec2 imgCoord = uv * size + vec2(-0.5, 0.5);
    vec2 coord = floor(imgCoord) * texel;
    vec2 pl = fract(imgCoord);
    vec4 left = textureGather(image, coord, 1);
    float edgeVote = abs(left.z - left.y) + abs(color.g - left.y) + abs(color.g - left.z);
    if (edgeVote <= 8.0 / 255.0) return;

    coord.x += texel.x;
    vec4 right = textureGather(image, coord + vec2(texel.x, 0.0), 1);
    vec4 upDown = vec4(textureGather(image, coord - vec2(0.0, texel.y), 1).wz,
                       textureGather(image, coord + vec2(0.0, texel.y), 1).yx);
    float mean = (left.y + left.z + right.x + right.w) * 0.25;
    left -= vec4(mean);
    right -= vec4(mean);
    upDown -= vec4(mean);
    float center = color.g - mean;
    float sum = dot(abs(left) + abs(right) + abs(upDown), vec4(1.0));
    float invDeviation = 2.181818 / sum;
    vec2 aWY = weightY(pl.x, pl.y + 1.0, upDown.x, invDeviation);
    aWY += weightY(pl.x - 1.0, pl.y + 1.0, upDown.y, invDeviation);
    aWY += weightY(pl.x - 1.0, pl.y - 2.0, upDown.z, invDeviation);
    aWY += weightY(pl.x, pl.y - 2.0, upDown.w, invDeviation);
    aWY += weightY(pl.x + 1.0, pl.y - 1.0, left.x, invDeviation);
    aWY += weightY(pl.x, pl.y - 1.0, left.y, invDeviation);
    aWY += weightY(pl.x, pl.y, left.z, invDeviation);
    aWY += weightY(pl.x + 1.0, pl.y, left.w, invDeviation);
    aWY += weightY(pl.x - 1.0, pl.y - 1.0, right.x, invDeviation);
    aWY += weightY(pl.x - 2.0, pl.y - 1.0, right.y, invDeviation);
    aWY += weightY(pl.x - 2.0, pl.y, right.z, invDeviation);
    aWY += weightY(pl.x - 1.0, pl.y, right.w, invDeviation);

    float minY = min(min(left.y, left.z), min(right.x, right.w));
    float maxY = max(max(left.y, left.z), max(right.x, right.w));
    float finalY = clamp(2.0 * aWY.y / aWY.x, minY, maxY);
    float deltaY = clamp(finalY - center, -23.0 / 255.0, 23.0 / 255.0);
    color.rgb = clamp(color.rgb + deltaY, 0.0, 1.0);
}
