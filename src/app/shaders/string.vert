#version 440
// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// Resonance: a string of light for each two bands, low to high, on two rails (strings_light.h).
//   1: the strings, each a blur as wide as it swings. 2: the rails. 3: a pin at each end of each string. 4: marks below.
layout(std140, binding = 0) uniform U {
    vec4 size; vec4 what;
    vec4 more[12];       // 0: where the picture is; 1: strings, pieces of a rail
} u;
layout(binding = 1) uniform sampler2D numbers;      // of each string: how far it swings, how loud its band is, how much it swings in two halves
layout(location = 0) out vec4 at;                   // from the middle of it, in pixels; how far down the string; what it is
layout(location = 1) flat out vec4 swing;
layout(location = 2) out vec3 ink;
const float foot = 0.900;                           // (as stereo_art.cpp has them)
float top(float across) { return 0.085 + 0.335 * smoothstep(0.0, 1.0, across); }
vec3 colour(float across) {
    const vec3 of[8] = vec3[](vec3(1.00, 0.018, 0.035), vec3(1.00, 0.028, 0.032), vec3(1.00, 0.095, 0.032), vec3(1.00, 0.230, 0.050), vec3(1.00, 0.450, 0.085), vec3(0.78, 0.590, 0.360), vec3(0.52, 0.620, 0.720), vec3(0.33, 0.560, 0.820));
    float x = clamp(across, 0.0, 0.9999) * 7.0;
    return mix(of[int(x)], of[int(x) + 1], fract(x));
}
vec4 string(int s) { return texelFetch(numbers, ivec2(clamp(s, 0, int(u.more[1].x) - 1), 0), 0); }
void put(vec2 p) { p = u.more[0].xy + p * u.more[0].zw; gl_Position = vec4(p.x * 2.0 - 1.0, u.size.w > 0.5 ? 1.0 - 2.0 * p.y : 2.0 * p.y - 1.0, 0.5, 1.0); }
void main() {
    const vec2 corner[6] = vec2[6](vec2(0,0), vec2(1,0), vec2(0,1), vec2(0,1), vec2(1,0), vec2(1,1));
    int layer = int(u.what.x + 0.5), id = gl_VertexIndex / 6;
    vec2 k = corner[gl_VertexIndex - id * 6], px = 1.0 / (u.more[0].zw * u.size.xy);
    float strings = u.more[1].x, high = u.more[0].w * u.size.y;
    swing = vec4(0.0);
    if (layer == 1) {
        int s = gl_InstanceIndex;
        float across = float(s) / (strings - 1.0), wide = 0.46 / strings / px.x;
        swing = vec4(string(s).xyz, wide);
        ink = colour(across);
        float reach = wide * swing.x + 2.0, x = (k.x * 2.0 - 1.0) * reach;
        at = vec4(x, 0.0, k.y, 1.0);
        put(vec2((float(s) + 0.5) / strings + x * px.x, mix(top(across), foot, k.y)));
    } else if (layer == 2) {
        float x = (float(id) + k.x) / u.more[1].y, across = clamp((x * strings - 0.5) / (strings - 1.0), 0.0, 1.0), reach = high * 0.0105 + 2.0, y = (k.y * 2.0 - 1.0) * reach;
        // (Brighter where what hangs from it rings.)
        float s = x * strings - 0.5, lit = 0.0;
        for (int i = int(floor(s)) - 3; i <= int(floor(s)) + 4; ++i) { float a = string(i).x, d = float(i) - s; lit += a * a * exp(-d * d / 3.0); }
        swing = vec4(min(lit, 2.0), high * 0.0095, float(gl_InstanceIndex), 0.0);
        ink = colour(across);
        float slope = gl_InstanceIndex == 0 ? (top(clamp(across + 0.01, 0.0, 1.0)) - top(clamp(across - 0.01, 0.0, 1.0))) / 0.02 * px.x / px.y : 0.0;
        at = vec4(x / px.x, y, 0.0, 2.0);
        put(vec2(x, gl_InstanceIndex == 0 ? top(across) : foot) + y * normalize(vec2(-slope, 1.0)) * px);
    } else if (layer == 3) {
        int s = gl_InstanceIndex % int(strings);
        float across = float(s) / (strings - 1.0), a = string(s).x, radius = max(high * 0.0025, 1.2) * (1.0 + 0.35 * a), reach = radius + 1.5;
        vec2 d = (k * 2.0 - 1.0) * reach;
        swing = vec4(a, radius, 0.0, 0.0);
        ink = colour(across);
        at = vec4(d, 0.0, 3.0);
        put(vec2((float(s) + 0.5) / strings, gl_InstanceIndex < int(strings) ? top(across) : foot) + d * px);
    } else {
        float across = float(gl_InstanceIndex) / (2.0 * strings - 2.0), x = (float(gl_InstanceIndex) * 0.5 + 0.5) / strings;
        bool whole = gl_InstanceIndex % 2 == 0;
        swing = vec4(whole ? 1.0 : 0.6, 0.0, 0.0, 0.0);
        ink = colour(across);
        at = vec4((k.x * 2.0 - 1.0) * 1.5, 0.0, 0.0, 4.0);
        put(vec2(x + at.x * px.x, mix(0.916, whole ? 0.930 : 0.9235, k.y)));
    }
}
