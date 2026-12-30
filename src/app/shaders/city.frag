#version 440
// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// The light the music gives the boulevard: what the lit picture has more than the dark one, window by window.
layout(location = 0) in vec2 at;
layout(location = 0) out vec4 color;
layout(std140, binding = 0) uniform U { vec4 size; vec4 level; vec4 sides; vec4 more; vec4 rise; vec4 quick; vec4 left[15]; vec4 right[15]; vec4 trail[30]; vec4 last[10]; vec4 stage[60]; vec4 width[30]; vec4 plot; vec4 keys[12]; } u;
layout(binding = 1) uniform sampler2D dark;
layout(binding = 2) uniform sampler2D full;
layout(binding = 3) uniform sampler2D map;
layout(binding = 4) uniform sampler2D signs;
const vec2 whole = vec2(2688.0, 1512.0);
// From 1 at `low` down to 0 at `high`. (smoothstep itself is undefined with its edges the other way round.)
float fall(float low, float high, float x) { return 1.0 - smoothstep(low, high, x); }
float column(int i, bool l) { return l ? u.left[i / 4][i % 4] : u.right[i / 4][i % 4]; }
// The bass of one side, so many seconds ago.
float trail(float ago, bool l) {
    float i = clamp(ago * 50.0, 0.0, 58.99);
    int a = int(i), side = l ? 0 : 15;
    return mix(u.trail[side + a / 4][a % 4], u.trail[side + (a + 1) / 4][(a + 1) % 4], fract(i));
}
// How large the picture is shown: it fills the window, but the lamp is never cut, and in a window narrower than sixteen to nine no wider
// than in that one: as wide as an upright screen it would flash (WCAG 2.2, tools/flash_films.py).
float fit() {
    float s = max(u.size.x / whole.x, u.size.y / whole.y);
    return u.level.w > 1.5 ? min(s, min(u.size.y / 1430.0, u.size.x / 2542.0)) : s;
}
// The lamp: glass that fills with light from the feet up, its own side's, brighter where that side's notes are, the
// deep ones at the foot; the tubes from their middle out. (r: how high up or how far out, b: which part.)
vec3 lamp(vec3 more, vec4 m, vec2 p, bool l) {
    float full = l ? u.rise.x : u.rise.y, note = m.r * 52.0;
    // (Both sides share the crown.)
    full = 0.10 + 1.05 * mix(full, 0.5 * (u.rise.x + u.rise.y), fall(0.0, 300.0, abs(p.x - 1344.0)));
    int i = int(note);
    float loud = mix(column(i, l), column(i + 1, l), fract(note));
    float glass = 0.035 + fall(-0.10, 0.10, m.r - 1.05 * full) * (0.34 + 0.75 * loud);
    vec3 warm = mix(vec3(1.10, 0.62, 0.42), vec3(1.0), smoothstep(0.15, 0.85, glass));      // coral while it is dim
    if (m.b > 0.7) return more * glass * warm * 0.9;                                          // in the floor
    if (m.b > 0.25 && m.b < 0.4) return more * glass * warm;
    float upper = u.quick.z, lower = u.quick.x;
    if (m.b > 0.45) {
        float v = m.b > 0.6 ? lower : upper;
        return more * (0.05 + 1.35 * fall(-0.16, 0.16, m.r - (0.02 + 1.15 * v)) * (0.45 + 0.75 * v));
    }
    // What falls on the wall and the floor: white of the glass, red of the tubes.
    vec3 white = min(more, more.b * vec3(2.1, 1.45, 1.0)), red = more - white;
    return white * (0.10 + 0.9 * full) * warm + red * (0.05 + 1.2 * mix(upper, lower, smoothstep(620.0, 1060.0, p.y)));
}
// A window, all of it from one loudness on; and (`stays`) the last one of its block, of the strongest note there, when it is quiet.
float lit(vec4 m, bool l, bool stays) {
    float note = m.r * 59.0;
    int i = int(note), three = min(i / 3, 19) + (l ? 0 : 20);
    float loud = mix(column(i, l), column(min(i + 1, 59), l), fract(note)), on = smoothstep(-0.05, 0.05, loud - m.g) * (0.80 + 0.35 * loud);
    return stays ? max(on, 0.70 * m.a * u.last[three / 4][three % 4]) : on;
}
void main() {
    float scale = fit();
    vec2 p = (at - 0.5) * u.size.xy / scale + whole * 0.5, uv = p / whole;
    vec3 more = max(pow(texture(full, uv).rgb, vec3(2.2)) - pow(texture(dark, uv).rgb, vec3(2.2)) - 0.003, 0.0);
    vec4 m = texture(map, uv);
    bool l = p.x < whole.x * 0.5;
    float note = m.r * 59.0;
    int i = int(note);
    float loud = mix(column(i, l), column(min(i + 1, 59), l), fract(note)), on = 0.0;
    if (u.level.w > 1.5) {
        color = vec4(lamp(more, m, p, l), 1.0);
        return;
    }
    bool port = u.level.w > 0.5;
    float side = l ? u.sides.x : u.sides.y;
    float window = lit(m, l, !port);
    if (m.b > 0.9 && !port) {
        // On the road the windows it mirrors, one running into the next as on wet ground.
        for (int k = 0; k < 10; ++k) {
            float turn = float(k) * 2.4, out_ = 9.0 * sqrt(float(k) + 1.0);
            vec4 by = texture(map, (p + vec2(cos(turn), 1.3 * sin(turn)) * out_) / whole);
            window += by.b > 0.9 ? lit(by, l, true) : window / float(k + 1);
        }
        window /= 11.0;
    }
    if (!port && m.b > 0.36 && m.b < 0.42) {                                          // an office of the two towers: a note's own
        int key = int(m.r * 25.5 + 0.5);
        on = key < 24 ? 1.25 * u.keys[(key + (l ? 0 : 24)) / 4][key % 4] : 0.0;
    } else if (m.b > 0.9) on = port ? 0.08 + 1.05 * loud : 0.95 * window;                   // the wet ground: on the road, the window it mirrors
    else if (m.b > 0.6 && port) on = 0.65 + 0.6 * u.level.y;                         // lamps
    else if (m.b > 0.6) on = 0.12 + 1.9 * u.level.y;                                // the car
    else if (m.b > 0.45) on = 0.30 + 0.75 * side + 0.35 * u.level.y;                 // neon
    else if (m.b > 0.1 && m.b < 0.25) on = 0.22 + 0.85 * side;                      // mist
    else if (m.b > 0.1) on = window;
    vec3 run = vec3(0.0);
    if (port) {
        // The bass runs away along the rails as light, the last second of it, and lights the mist under them and the water.
        float f = (l ? p.x : whole.x - p.x) / 1010.0, rail = 643.0 + 196.0 * f;
        if (f < 1.0) {
            float far = (1.0 / (1.0 - f * 0.75) - 1.0) / 3.0, v = trail(far * 0.95, l) * fall(0.9, 1.0, f);
            v *= v;
            if (m.b > 0.45 && m.b < 0.6 && abs(p.y - rail) < 17.0) on = 0.12 + 4.0 * v;
            else if (m.b > 0.9) on += 1.1 * v * fall(1150.0, 1500.0, p.y);
            else if (m.b < 0.25 && m.b > 0.1 && p.y > rail) on = on * 0.75 + 1.0 * v;
            // Its shine on the rail and in the air over it, smaller the further it is.
            float size = 1.0 - 0.72 * f, off = abs(p.y - rail) / size;
            run = (l ? vec3(0.10, 0.72, 1.0) : vec3(1.0, 0.13, 0.62)) * v * (0.85 * exp(-off * off / 60.0) + 0.16 * exp(-off / 34.0)) * fall(0.84, 0.92, f);
        }
    }
    vec3 tube = pow(texture(signs, uv).rgb, vec3(2.2));
    float strong = u.level.w < 0.5 && p.x < 600.0 ? 0.40 + 0.9 * u.sides.x : 0.45 + 0.6 * u.level.x + 0.45 * u.level.y;
    if (port) {
        // The meters on the two signs, a step at a time.
        vec2 q = p - (l ? vec2(290.0, 192.0) : vec2(2104.0, 277.0));
        strong = 0.75 + 0.45 * u.level.y;
        if (q.y > 104.0) {
            float at = floor((q.y - 316.0) / -19.0 + 1.0), now = (l ? u.rise.x : u.rise.y) * 12.5;
            strong = 0.05 + 0.85 * smoothstep(at - 0.5, at + 0.5, now);
        }
    }
    color = vec4(more * on + run + tube * strong * 1.3, 1.0);
}
