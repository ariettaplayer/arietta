#version 440
// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// The boulevard or the harbour as it is seen: the dark picture, the light on it and its glow and the wet ground.
layout(location = 0) in vec2 at;
layout(location = 0) out vec4 color;
layout(std140, binding = 0) uniform U { vec4 size; vec4 level; vec4 sides; vec4 more; vec4 rise; vec4 quick; vec4 left[15]; vec4 right[15]; vec4 trail[30]; vec4 last[10]; vec4 stage[60]; vec4 width[30]; vec4 plot; vec4 keys[12]; } u;
layout(binding = 1) uniform sampler2D sharp;
layout(binding = 2) uniform sampler2D glow;
layout(binding = 3) uniform sampler2D dark;
layout(binding = 4) uniform sampler2D map;
const vec2 whole = vec2(2688.0, 1512.0), middle = vec2(1344.0, 968.0);     // where the street vanishes
// From 1 at `low` down to 0 at `high`. (smoothstep itself is undefined with its edges the other way round.)
float fall(float low, float high, float x) { return 1.0 - smoothstep(low, high, x); }
float hash(vec2 p) { return fract(sin(dot(p, vec2(127.1, 311.7))) * 43758.5453); }
float scale;
// How large the picture is shown: it fills the window, but the lamp is never cut, and in a window narrower than sixteen to nine no wider
// than in that one: as wide as an upright screen it would flash (WCAG 2.2, tools/flash_films.py).
float fit() {
    float s = max(u.size.x / whole.x, u.size.y / whole.y);
    return u.level.w > 1.5 ? min(s, min(u.size.y / 1430.0, u.size.x / 2542.0)) : s;
}
vec2 there(vec2 p) {                        // a place in the picture, in what was drawn before
    vec2 q = (p - whole * 0.5) * scale / u.size.xy + 0.5;
    return vec2(q.x, u.size.z > 0.5 ? 1.0 - q.y : q.y);
}
// Rain, as much as there is treble: thin streaks, falling with the music's time.
float rain(vec2 p, float size, float much) {
    p.x += p.y * 0.13;
    vec2 g = vec2(p.x / (8.0 * size), p.y / (170.0 * size));
    float column = floor(g.x), y = g.y - u.more.y * (4.6 + 1.6 * hash(vec2(column, 3.0))) + hash(vec2(column, 7.0)) * 19.0;
    float drop = smoothstep(0.0, 0.16, much - hash(vec2(column, floor(y)))), f = fract(y);
    return drop * fall(0.0, 0.16, abs(fract(g.x) - 0.5)) * smoothstep(0.0, 0.30, f) * fall(0.30, 0.36, f);
}
// Where it falls into the water: small rings, soon gone.
float drops(vec2 p, float much) {
    float z = 1.0 / (0.12 + clamp((p.y - 1070.0) / 440.0, 0.0, 1.0));
    vec2 g = vec2((p.x - middle.x) * z / 95.0, z * 9.0), cell = floor(g);
    float turn = u.level.z * 2.1 + hash(cell) * 7.0, age = fract(turn), dice = hash(cell + floor(turn) * 17.0);
    vec2 d = fract(g) - 0.5 - 0.22 * (vec2(hash(cell + dice), hash(cell - dice)) - 0.5);
    return smoothstep(0.0, 0.16, much - dice) * fall(0.0, 0.055, abs(length(d) - 0.34 * age)) * (1.0 - age) * (1.0 - age);
}
void main() {
    scale = fit();
    vec2 p = (at - 0.5) * u.size.xy / scale + whole * 0.5, q = p;
    float wet = texture(map, p / whole).a;
    bool sea = u.level.w > 0.5 && u.level.w < 1.5;
    if (sea && wet > 0.01) {
        // Still water: a slow swell.
        float near = clamp((p.y - 1070.0) / 440.0, 0.0, 1.0), z = 1.0 / (0.12 + near), x = (p.x - middle.x) * z / 400.0;
        float swell = sin(x * 2.1 + z * 9.0 + u.level.z * 0.8) * sin(z * 17.0 - x * 1.3 - u.level.z * 0.6) + 0.5 * sin(z * 31.0 + x * 0.7 + u.level.z * 1.3);
        q += vec2(7.0, 3.0) * swell * (0.25 + near) * wet * (0.5 + 0.9 * u.level.x);
        if (texture(map, q / whole).a < 0.5) q = p;
    }
    vec3 base = pow(texture(dark, q / whole).rgb, vec3(2.2)), light = texture(sharp, there(q)).rgb;
    if (u.level.w > 1.5) base *= 1.0 - 0.72 * texture(map, p / whole).g;      // (glass without light in it is dark)
    vec3 c = base + light;
    float side = (p.x - middle.x) / 1344.0;
    c += texture(glow, there(p)).rgb * 0.50;
    if (sea) {
        float much = 0.62 * u.more.x;
        vec3 wash = mix(vec3(0.30, 0.55, 0.70), vec3(0.75, 0.42, 0.62), smoothstep(-0.5, 0.5, side));
        c += wash * (0.10 * rain(p, 1.0, much) + 0.16 * rain(p + 531.0, 1.7, much) + 0.20 * rain(p + 97.0, 2.6, much * 0.6)) * (0.75 + 1.1 * u.more.x);
        if (wet > 0.5) c += wash * 0.30 * drops(p, much * 0.75);
    }
    if (u.level.w > 1.5) {                  // the room goes on in the dark beside the picture, and over and under it
        float out_ = fall(1100.0, 1344.0, abs(p.x - middle.x)) * fall(756.0, 1050.0, abs(p.y - 756.0));
        c = mix(vec3(0.0018, 0.0018, 0.0022), c, out_);
    }
    c = mix(c, 0.8 + 0.2 * (1.0 - exp(-(c - 0.8) / 0.2)), step(0.8, c));
    float n = hash(gl_FragCoord.xy) / 255.0;
    color = vec4(pow(c, vec3(1.0 / 2.2)) + n - 0.5 / 255.0, 1.0);
}
