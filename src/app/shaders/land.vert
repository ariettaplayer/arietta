#version 440
// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// Spectral landscape: the frequencies across, the loudness upward, and what was heard before behind what is heard now.
//   1: the land itself, dark, which hides what lies behind it. 2: a point of light for each place of each moment.
//   3: what is lit under the line of this moment. 4: that line.
layout(std140, binding = 0) uniform U {
    vec4 size; vec4 what;
    vec4 more[12];       // 0: how wide the scale is in front, how far the land runs out at its ends (of the scale), places across, and of the line
                         // 1: the foot in front, how loud it is; the foot at the back, how high the loudest reaches
                         // 2: how much light a place has
} u;
layout(binding = 1) uniform sampler2D numbers;      // each moment: how high each band is, and how long ago it was (0 to 1)
layout(location = 0) out vec2 across;
layout(location = 1) out vec4 light;
layout(location = 2) out vec2 at;
const int bands = 120;
float band(int b, int row) { return texelFetch(numbers, ivec2(clamp(b, 0, bands - 1), row), 0).x; }
float age(int row) { return texelFetch(numbers, ivec2(0, row), 0).y; }
// How high the land is at a place of the scale (0 to 1). Beyond its ends nothing is heard: it runs out to the ground.
float height(float s, int row) {
    float f = clamp(s, 0.0, 1.0) * float(bands) - 0.5;
    int b = int(floor(f));
    float t = f - float(b), p = band(b - 1, row), q = band(b, row), r = band(b + 1, row), v = band(b + 2, row);
    float h = max(0.0, 0.5 * (2.0 * q + (r - p) * t + (2.0 * p - 5.0 * q + 4.0 * r - v) * t * t + (3.0 * q - p - 3.0 * r + v) * t * t * t));
    float out_of = clamp(max(-s, s - 1.0) / u.more[0].y, 0.0, 1.0);
    return h * (1.0 - out_of * out_of * (3.0 - 2.0 * out_of));
}
float nearness(float a) { return (1.0 / (1.0 + 1.5 * a) - 0.4) / 0.6; }         // 1 in front, 0 at the back
vec2 place(float s, float h, float a) {
    float n = nearness(a), wide = u.more[0].x * mix(0.575, 1.0, n);
    return vec2(0.5 + (s - 0.5) * wide, mix(u.more[1].z, u.more[1].x, n) - u.more[1].w * h * mix(0.4, 1.0, n));
}
// The colour of a moment: gold as it comes, then embers, rose, and violet before it is gone.
vec3 ink(float n) {
    const vec3 of[6] = vec3[](vec3(0.050, 0.020, 0.110), vec3(0.220, 0.034, 0.180), vec3(0.600, 0.060, 0.140), vec3(0.950, 0.115, 0.080), vec3(1.000, 0.170, 0.042), vec3(1.000, 0.290, 0.050));
    float x = clamp(n, 0.0, 0.9999) * 5.0;
    return mix(of[int(x)], of[int(x) + 1], fract(x));
}
void put(vec2 p, float deep) { at = p; gl_Position = vec4(p.x * 2.0 - 1.0, u.size.w > 0.5 ? 1.0 - 2.0 * p.y : 2.0 * p.y - 1.0, 0.02 + 0.95 * deep, 1.0); }
void main() {
    const vec2 corner[6] = vec2[6](vec2(0,0), vec2(1,0), vec2(0,1), vec2(0,1), vec2(1,0), vec2(1,1));
    int layer = int(u.what.x + 0.5), id = gl_VertexIndex / 6, columns = int((layer > 2 ? u.more[0].w : u.more[0].z) + 0.5), row = gl_InstanceIndex;
    vec2 k = corner[gl_VertexIndex - id * 6];
    float skirt = u.more[0].y, whole = 1.0 + 2.0 * skirt, tall = min(u.size.y, u.size.x * 0.5625);        // (in an upright window it is no larger)
    across = vec2(0.0);
    if (layer == 1) {
        int r = row + int(k.y);
        float s = (float(id) + k.x) / float(columns) * whole - skirt, a = age(r), h = height(s, r);
        light = vec4(ink(nearness(a)) * (0.35 + 1.3 * h), 1.0 - smoothstep(0.75, 0.98, a));
        put(place(s, h, a), a);
    } else if (layer == 2) {
        int r = row + 1;
        float s = (float(id) + 0.5) / float(columns) * whole - skirt, a = age(r), h = height(s, r), n = nearness(a);
        float reach = tall * (0.00048 + 0.00080 * n), least = 0.85, full = min(1.0, reach / least);
        reach = max(reach, least) + 0.75;
        // (Those far from any sound are hardly there.)
        float shine = (0.13 + 1.15 * smoothstep(0.02, 0.45, h) + 1.7 * h) * mix(0.50, 1.0, n) * (1.0 - smoothstep(0.80, 0.99, a)) * full * full * u.more[2].x;
        light = vec4(ink(n) * shine, reach);
        across = k * 2.0 - 1.0;
        vec2 p = place(s, h, a) + across * reach / u.size.xy;
        put(p, max(0.0, a - 0.004));
        if (shine < 0.002) gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
    } else if (layer == 3) {
        float s = (float(id) + k.x) / float(columns) * whole - skirt, h = height(s, 0);
        vec2 top = place(s, h, 0.0), foot = place(s, 0.0, 0.0);
        light = vec4(ink(0.97), h);
        across = vec2(0.0, k.y);
        put(mix(top, foot, k.y), 0.0);
    } else {
        float step_ = whole / float(columns), s = (float(id) + k.x) * step_ - skirt, near = 0.6 * step_;
        vec2 p = place(s, height(s, 0), 0.0);
        vec2 along = (place(s + near, height(s + near, 0), 0.0) - place(s - near, height(s - near, 0), 0.0)) * u.size.xy;
        along = normalize(along);
        float reach = max(tall * 0.0044, 2.6);
        across = vec2(0.0, k.y * 2.0 - 1.0);
        light = vec4(vec3(1.0), reach);
        put(p + across.y * reach * vec2(-along.y, along.x) / u.size.xy, 0.0);
    }
}
