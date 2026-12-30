#version 440
// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// The spectrum in glass tubes (TubeBars.qml): each stands on the floor and is as high as its bar, the light in it brightest at its
// upper end; a mark of light where it was highest. Light between them is added to what lies under it.
layout(location = 0) in vec2 qt_TexCoord0;
layout(location = 0) out vec4 fragColor;
layout(std140, binding = 0) uniform buf {
    mat4 qt_Matrix;
    float qt_Opacity;
    vec2 size;              // of the item, in pixels
    vec4 place;             // the left and right end of the bars, their top (a full bar's) and the floor
} u;
layout(binding = 1) uniform sampler2D rows;       // sound_rows.h: the bars, and their peaks
const float BARS = 48.0;

float row(int k, int which) { vec2 t = texelFetch(rows, ivec2(k, which), 0).rg; return (t.r * 256.0 + t.g) * 255.0 / 65535.0; }
float ink(float d) { return clamp(0.5 - d, 0.0, 1.0); }
float bump(float x, float at, float wide) { float d = (x - at) / wide; return exp(-d * d); }
// The light in the tube from its upper end (0) down to the floor (1), and what of it is in the glass there.
const int STEPS = 12;
const float AT[STEPS] = float[STEPS](0.0, 0.10, 0.15, 0.20, 0.25, 0.30, 0.35, 0.40, 0.47, 0.58, 0.72, 1.0);
const vec3 CORE[STEPS] = vec3[STEPS](vec3(0.990, 0.950, 0.880), vec3(0.985, 0.925, 0.845), vec3(0.985, 0.900, 0.800), vec3(0.990, 0.865, 0.745),
    vec3(0.990, 0.805, 0.650), vec3(0.980, 0.720, 0.545), vec3(0.930, 0.630, 0.450), vec3(0.840, 0.515, 0.355), vec3(0.670, 0.370, 0.255),
    vec3(0.400, 0.220, 0.165), vec3(0.250, 0.147, 0.123), vec3(0.180, 0.112, 0.092));
const vec3 WALL[STEPS] = vec3[STEPS](vec3(0.500, 0.390, 0.350), vec3(0.690, 0.500, 0.425), vec3(0.730, 0.490, 0.405), vec3(0.720, 0.450, 0.350),
    vec3(0.690, 0.400, 0.310), vec3(0.640, 0.350, 0.270), vec3(0.590, 0.315, 0.245), vec3(0.540, 0.290, 0.225), vec3(0.480, 0.260, 0.200),
    vec3(0.390, 0.215, 0.170), vec3(0.290, 0.165, 0.137), vec3(0.260, 0.145, 0.120));
vec3 within(vec3 of[STEPS], float t) {
    vec3 c = of[0];
    for (int i = 1; i < STEPS; ++i) c = mix(c, of[i], clamp((t - AT[i - 1]) / (AT[i] - AT[i - 1]), 0.0, 1.0));
    return c;
}

void main() {
    vec2 p = qt_TexCoord0 * u.size;
    float slot = (u.place.y - u.place.x) / BARS, half_wide = slot * 0.315, tall = u.place.w - u.place.z, fine = max(1.0, slot / 26.0);
    int here = int(floor((p.x - u.place.x) / slot));
    vec4 c = vec4(0.0);
    vec3 light = vec3(0.0);
    for (int k = max(0, here - 2); k <= min(47, here + 2); ++k) {
        float x = p.x - (u.place.x + (float(k) + 0.5) * slot);
        float high = row(k, 0) * tall, top = u.place.w - high;
        // Its light on what is round it, less the lower down.
        float down = clamp((p.y - top) / max(high, 1.0), 0.0, 1.0);
        float away = length(vec2(max(abs(x) - half_wide, 0.0), max(max(top - p.y, p.y - u.place.w), 0.0)));
        light += vec3(0.92, 0.52, 0.34) * (0.12 * exp(-away / (slot * 0.10)) + 0.085 * exp(-away / (slot * 0.60))) * (1.0 - 0.94 * smoothstep(0.12, 0.72, down)) * smoothstep(0.0, 3.0, high);
        // The mark at its highest: a short bar of light with cut ends.
        float peak = u.place.w - row(k, 1) * tall - half_wide * 0.36, mark_half = half_wide * 1.12, thick = max(1.4, half_wide * 0.25);
        vec2 m = vec2(abs(x), abs(p.y - peak));
        float d = max(m.y - thick, m.x + m.y * 0.8 - mark_half);
        float seen = smoothstep(0.0, 3.0, row(k, 1) * tall);
        light += vec3(1.0, 0.30, 0.10) * seen * (0.30 * exp(-max(d, 0.0) / (thick * 1.2)) + 0.085 * exp(-length(vec2(max(m.x - mark_half, 0.0), m.y)) / (thick * 5.0)));
        light += vec3(1.0, 0.35, 0.14) * seen * 0.10 * exp(-m.y / (thick * 0.3)) * (1.0 - smoothstep(mark_half, mark_half * 2.1, m.x));
        if (k == here) {
            vec3 bar = mix(vec3(0.960, 0.440, 0.260), vec3(1.0, 0.740, 0.560), ink(max(m.y - thick * 0.45, m.x - mark_half * 0.80)));
            c = mix(c, vec4(bar, 1.0), ink(d) * seen);
        }
        if (k != here || high < 1.0) continue;

        // The tube: a rounded end above, a foot below.
        float r = min(half_wide, high * 0.5), n = abs(x) / half_wide;
        float end = top + r;
        float tube = p.y < end ? length(vec2(x, p.y - end) / vec2(half_wide / r, 1.0)) - r : abs(x) - half_wide;
        // (The foot is round too, seen a little from above.)
        float round_foot = half_wide * 0.16 * sqrt(max(0.0, 1.0 - n * n));
        tube = max(tube, p.y - (u.place.w + round_foot));
        float in_it = ink(tube);
        if (in_it <= 0.0) continue;
        float t = clamp((p.y - top) / max(high, 1.0), 0.0, 1.0), edge = -tube;
        vec3 body = within(CORE, t), wall = within(WALL, t);
        // The light, rounded above as the glass is.
        float core_half = half_wide * 0.55, core_top = top + min(r * 0.86, high * 0.4) + core_half;
        float core = p.y < core_top ? length(vec2(x, p.y - core_top)) - core_half : abs(x) - core_half;
        // The wall of the tube: a dark line inside its edge and one beside the light, as thick glass has.
        vec3 glass = wall * (1.0 - 0.24 * bump(edge, half_wide * 0.14, fine * 1.1) - 0.24 * bump(core, half_wide * 0.09, fine * 1.1));
        // Above the light it is clear, and one sees through it.
        float dome = (1.0 - smoothstep(core_top - core_half * 1.02, core_top - core_half * 0.15, p.y)) * (1.0 - ink(core));
        glass = mix(glass, vec3(0.190, 0.148, 0.140) * (0.75 + 0.5 * smoothstep(0.0, half_wide * 0.5, edge)), dome * 0.88);
        glass += body * 0.16 * exp(-max(core, 0.0) / (half_wide * 0.10)) * (1.0 - smoothstep(0.35, 0.7, t));
        glass = mix(glass, body, ink(core));
        // Its edge is a line of light.
        vec3 rim = mix(vec3(0.930, 0.740, 0.640), wall * 1.42 + 0.03, smoothstep(0.12, 0.45, t));
        glass = mix(glass, rim, 0.92 * bump(edge, fine * 0.8, fine * mix(0.95, 0.70, dome)));
        // What the glass mirrors of the room, best seen where the light has gone.
        float pale = 0.14 + 0.44 * bump(t, 0.56, 0.17) * smoothstep(60.0, 200.0, high);
        glass = mix(glass, vec3(0.800, 0.690, 0.650), pale * (bump(x, -half_wide * 0.68, fine * 0.75) + 0.9 * bump(x, half_wide * 0.50, fine * 0.70)) * (1.0 - dome) * smoothstep(0.02, 0.10, t));
        // A window's light in the rounded end, and the light's own in its shoulders.
        vec2 spot = (p - vec2(u.place.x + (float(k) + 0.5) * slot + half_wide * 0.06, top + r * 0.50)) / vec2(r * 0.34, r * 0.25);
        glass += vec3(0.86, 0.93, 1.0) * 0.80 * exp(-dot(spot, spot) * 1.5) * smoothstep(3.0, 7.0, half_wide) * (1.0 - ink(core));
        glass += vec3(1.0, 0.78, 0.66) * 0.42 * bump(abs(x), half_wide * 0.80, half_wide * 0.10) * bump(p.y, end - r * 0.02, r * 0.16);
        // The foot, a thick disc of glass in which the light collects.
        float foot = u.place.w + round_foot - p.y;
        float fire = 0.70 * bump(foot, half_wide * 0.24, half_wide * 0.11) * (0.65 + 0.35 * bump(n, 0.0, 0.5)) + 0.34 * bump(foot, half_wide * 0.62, half_wide * 0.12)
            + 0.16 * bump(foot, half_wide * 0.02, half_wide * 0.10) + 0.30 * bump(n, 0.90, 0.08) * bump(foot, half_wide * 0.85, half_wide * 0.55) + 0.16 * bump(n, 0.90, 0.10) * (1.0 - smoothstep(0.0, half_wide * 6.0, foot));
        glass += vec3(1.0, 0.70, 0.50) * fire * smoothstep(8.0, 30.0, high);
        c = mix(c, vec4(glass, 1.0), in_it);
    }
    // On the floor the light of each lies before it.
    if (p.y > u.place.w && here >= 0 && here < 48) {
        float x = (p.x - (u.place.x + (float(here) + 0.5) * slot)) / half_wide;
        light += vec3(0.42, 0.24, 0.18) * (p.y < u.place.w + half_wide * 0.55 ? 0.62 : 0.10) * exp(-(p.y - u.place.w) / (half_wide * 1.1)) * exp(-x * x * 0.8) * smoothstep(0.0, 0.3, row(here, 0));
    }
    vec3 out_light = light * (1.0 - c.a);
    out_light += (fract(sin(dot(gl_FragCoord.xy, vec2(12.9898, 78.233))) * 43758.5453) - 0.5) / 255.0 * step(0.004, out_light.r);
    fragColor = vec4(c.rgb + max(out_light, 0.0), c.a) * u.qt_Opacity;
}
