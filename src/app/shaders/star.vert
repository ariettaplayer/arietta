#version 440
// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// Constellation: every note in its place on a spiral, the twelve of an octave round it, C at the top, an octave a turn
// (stars_light.h, StereoArt::place_of). 1: the spiral. 2: the light inside a chord. 3: the lines between notes that belong
// together. 4: the notes. 5: a ring round the root of a chord.
layout(std140, binding = 0) uniform U {
    vec4 size; vec4 what;
    vec4 more[12];       // 0: how large it is, in pixels; notes; the lowest of them; pieces of the spiral
                         // 1: the middle of the chord, its corners, how much light there is in it. 2: its colour, its root
} u;
layout(binding = 1) uniform sampler2D numbers;      // row 0: how bright each note is. 1: the lines, from which note to which, how strong. 2: the chord's corners
layout(location = 0) out vec4 at;                   // from the middle of it, in pixels; how large it is; what it is
layout(location = 1) out vec4 ink;                  // its colour, and how bright
float glow(int n) { return n < 0 || n >= int(u.more[0].y) ? 0.0 : texelFetch(numbers, ivec2(n, 0), 0).x; }
vec2 place(float n) {
    float angle = (n + u.more[0].z) * 0.52359878, r = 0.075 + 0.335 * n / (u.more[0].y - 1.0);
    return r * vec2(sin(angle), -cos(angle));
}
// The low notes gold, the high ones blue.
vec3 tone(float n) { return mix(vec3(1.00, 0.165, 0.030), vec3(0.040, 0.360, 1.00), smoothstep(16.0, 51.0, n)); }
void put(vec2 p) {          // (from the middle, in units of its size)
    p = 0.5 + p * u.more[0].x / u.size.xy;
    gl_Position = vec4(p.x * 2.0 - 1.0, u.size.w > 0.5 ? 1.0 - 2.0 * p.y : 2.0 * p.y - 1.0, 0.5, 1.0);
}
void main() {
    const vec2 corner[6] = vec2[6](vec2(0,0), vec2(1,0), vec2(0,1), vec2(0,1), vec2(1,0), vec2(1,1));
    int layer = int(u.what.x + 0.5), id = gl_VertexIndex / 6;
    vec2 k = corner[gl_VertexIndex - id * 6];
    float tall = u.more[0].x, fine = max(tall / 1440.0, 0.55), px = 1.0 / tall;
    at = vec4(0.0);
    if (layer == 1) {
        float n = (float(id) + k.x) / u.more[0].w * (u.more[0].y - 1.0), reach = 1.6 * fine + 1.0, y = (k.y * 2.0 - 1.0) * reach, lit = 0.0;
        // (Lit round a note that sounds, as far as the next.)
        for (int i = int(floor(n)) - 2; i <= int(floor(n)) + 3; ++i) { float g = glow(i), d = float(i) - n; lit += g * g * exp(-d * d * 1.3); }
        ink = vec4(mix(mix(vec3(0.120, 0.070, 0.032), vec3(0.040, 0.066, 0.100), smoothstep(16.0, 51.0, n)), tone(n), min(lit, 1.0)), 0.85 + 1.0 * lit);
        at = vec4(0.0, y, 1.5 * fine, 1.0);
        put(place(n) + y * px * normalize(place(n)));
    } else if (layer == 2) {
        int i = gl_InstanceIndex, count = int(u.more[1].z);
        vec2 middle = u.more[1].xy, p = gl_VertexIndex == 0 ? middle : texelFetch(numbers, ivec2((i + gl_VertexIndex - 1) % count, 2), 0).xy;
        ink = vec4(u.more[2].xyz * u.more[2].xyz, u.more[1].w);
        at = vec4(gl_VertexIndex == 0 ? 0.0 : 1.0, 0.0, 0.0, 2.0);
        put(p);
    } else if (layer == 3) {
        vec4 join = texelFetch(numbers, ivec2(gl_InstanceIndex, 1), 0);
        vec2 a = place(join.x), b = place(join.y), way = normalize(b - a);
        float reach = 1.2 * fine + 1.0, y = (k.y * 2.0 - 1.0) * reach;
        ink = vec4(mix(mix(tone(join.x), tone(join.y), k.x), vec3(1.0, 0.95, 0.88), 0.14), 2.6 * join.z * join.z);
        at = vec4(0.0, y, 0.95 * fine, 3.0);
        put(mix(a, b, k.x) + y * px * vec2(-way.y, way.x));
    } else if (layer == 4) {
        int n = gl_InstanceIndex;
        float g = glow(n), radius = tall * (0.0021 + 0.0066 * g), reach = max(radius + 2.0, tall * max(0.115 * g * g, 0.060 * g));
        vec2 d = (k * 2.0 - 1.0) * reach;
        ink = vec4(tone(float(n)), g);
        at = vec4(d, max(radius, 1.0), 4.0);
        put(place(float(n)) + d * px);
    } else {
        float radius = 0.030 * tall, reach = radius + 4.0 * fine;
        vec2 d = (k * 2.0 - 1.0) * reach;
        ink = vec4(mix(tone(u.more[2].w), vec3(1.0, 0.95, 0.88), 0.3), u.more[1].w);
        at = vec4(d, radius, 5.0);
        put(place(u.more[2].w) + d * px);
    }
}
