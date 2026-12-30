#version 440
// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// A channel's level in a glass tube (GlassTube.qml): a rod of light in it as far as the RMS, tinted glass on to the peak with a ring at
// its end, clear glass to full scale, and a red mark at the highest of the last seconds. Its light is added to what is round it.
layout(location = 0) in vec2 qt_TexCoord0;
layout(location = 0) out vec4 fragColor;
layout(std140, binding = 0) uniform buf {
    mat4 qt_Matrix;
    float qt_Opacity;
    vec2 size;              // of the item, in pixels
    vec4 place;             // where the scale begins and ends, the middle of the tube, and half its height
    float lit;              // the ends of the light, of the tinted glass, and the mark: pixels from the scale's beginning
    float peak;
    float hold;             // (below 0: none)
    vec4 glow;              // the colour of the light, and of the glass it stands in
    vec4 tinge;
} u;
float ink(float d) { return clamp(0.5 - d, 0.0, 1.0); }
float bump(float x, float at, float wide) { float d = (x - at) / wide; return exp(-d * d); }
float box(vec2 p, vec2 a, vec2 b, float r) { vec2 h = (b - a) * 0.5, q = abs(p - (a + b) * 0.5) - h + r; return length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - r; }
// The rim of a disc across the tube at x, seen a little from the side; how far from its line, in pixels, and which half (1: the near one).
vec2 disc(vec2 p, float x, vec2 r) {
    vec2 q = vec2(p.x - x, p.y), n = q / r;
    float l = max(length(n), 0.001);
    return vec2(abs(l - 1.0) * l / max(length(n / r), 0.0001), smoothstep(-r.x * 0.5, r.x * 0.5, q.x));
}

void main() {
    float h = u.place.w, wide = u.place.y - u.place.x, px = max(1.0, h / 40.0);
    vec2 p = qt_TexCoord0 * u.size - vec2(u.place.x, u.place.z);
    float v = p.y / h, a = abs(v);
    float end = wide + h * 0.10, bend = h * 0.17;
    // Where the discs stand, their nearest points to the right.
    float round_end = bend * sqrt(max(0.0, 1.0 - min(1.0, a * a))), rod_end = bend * 0.42 * sqrt(max(0.0, 1.0 - min(1.0, v * v / 0.16)));
    float lit = ink(p.x - (u.lit - bend + round_end)), tint = ink(p.x - (u.peak - bend + round_end));
    float on = smoothstep(0.0, h * 0.4, u.lit), some = smoothstep(0.0, h * 0.4, u.peak);
    vec3 lamp = u.glow.rgb, pale = u.tinge.rgb, room = vec3(0.92, 0.95, 1.0);
    vec3 faint = pale * mix(vec3(1.0), vec3(1.04, 0.84, 0.80), step(0.8, pale.r));      // (redder where it is only tinted)

    // Beside the tube its light on the wall.
    float along = max(max(h * 0.1 - p.x, p.x - u.lit), 0.0), off = length(vec2(along, max(abs(p.y) - h, 0.0)));
    vec3 light = pale * on * (0.085 * exp(-off / (h * 0.50)) + 0.035 * exp(-off / (h * 1.1))) * (1.0 - smoothstep(h * 1.6, h * 2.8, off + h));
    vec4 c = vec4(0.0);

    // The glass before the scale, with the channel's letter in it.
    float cap = box(p, vec2(-h * 1.54, -h), vec2(h * 0.30, h), h * 0.17);
    vec3 block = vec3(0.128, 0.132, 0.137) + lamp * 0.05 * on * smoothstep(-h * 0.9, 0.0, p.x);
    block += mix(room, lamp, 0.5) * (0.17 * bump(cap, -0.035 * h, px * 0.8) * (0.7 + 0.5 * bump(p.x, -h * 1.5, h * 0.12)) + 0.035 * bump(cap, -h * 0.13, h * 0.05));
    c = mix(c, vec4(block, 1.0), ink(cap));

    float tube = max(abs(p.y) - h, max(-p.x - h * 0.02, p.x - end + bend - round_end));
    if (tube < 1.0) {
        // Clear, tinted, and lit from within.
        vec3 glass = vec3(0.078, 0.080, 0.085);
        glass = mix(glass, vec3(0.060) + faint * 0.098, tint * some);
        glass = mix(glass, pale * (0.300 + 0.115 * exp(-max(a - 0.40, 0.0) / 0.16)), lit * on);
        // The tube within it, that holds the rod.
        float in_rod = ink((a - 0.40) * h) * ink(p.x - (end - bend * 1.6 + rod_end));
        glass += (room * 0.032 * (1.0 - tint) + faint * 0.075 * tint * (1.0 - lit) + lamp * 0.075 * lit) * in_rod;
        glass += (room * 0.030 * (1.0 - lit) + pale * 0.055 * tint + lamp * 0.20 * lit * on) * bump(a, 0.405, 0.018 + 0.4 / h) * step(p.x, end - bend);
        // Empty, the rod mirrors the window above and the floor below.
        float bare = (1.0 - lit * on) * ink((a - 0.285) * h) * ink(p.x - (end - bend * 1.6 + rod_end)) * step(h * 0.10, p.x);
        glass += bare * (faint * 0.095 * tint + mix(room, faint, tint * 0.5) * (0.215 * bump(v, -0.225, 0.050) + 0.075 * bump(v, 0.215, 0.070)));
        // Its light: even, a little less at the edges.
        float from = h * 0.185 - bend * 0.35 * sqrt(max(0.0, 1.0 - min(1.0, v * v / 0.08)));
        float rod = max((a - 0.285) * h, max(from - p.x, p.x - (u.lit - bend + rod_end * 2.2)));
        vec3 core = mix(mix(lamp, pale, 0.28) * 0.965, min(lamp * 1.01, 1.0), (1.0 - smoothstep(0.10, 0.285, a)));
        glass += lamp * 0.13 * on * exp(-max(rod, 0.0) / (h * 0.06));
        glass = mix(glass, core, ink(rod) * on);
        // The edges of the tube: two lines above, two below.
        float line = bump(a, 0.968, 0.4 * px / h + 0.010) + 0.42 * bump(a, 0.905, 0.4 * px / h + 0.010), under = v > 0.0 ? 0.85 : 1.0;
        glass += (room * 0.055 * (1.0 - tint) + pale * 0.115 * tint * (1.0 - lit) + lamp * 0.36 * lit * on) * line * under;
        // The discs: where the scale begins, where the light and the peak end, and at full scale.
        vec2 d = disc(p, h * 0.06, vec2(bend, h * 0.97));
        float seen = ink(d.x - px * 0.30) * step(a, 0.985);
        glass = mix(glass, mix(room * 0.30, lamp * 0.62, on), seen * mix(0.75, 0.50, d.y));
        d = disc(p, h * 0.17, vec2(bend * 0.45, h * 0.39));
        glass = mix(glass, mix(room * 0.22, lamp * 0.70, on), ink(d.x - px * 0.30) * 0.8 * (1.0 - d.y));
        float gate = bump(p.x, h * 0.01, h * 0.055) * (0.25 + 0.75 * (1.0 - smoothstep(0.1, 0.95, a)));
        glass += mix(room * 0.10, lamp * 0.70, on) * gate;
        d = disc(p, u.lit - bend, vec2(bend, h * 0.985));
        glass = mix(glass, lamp * 0.95, ink(d.x - px * 0.30) * d.y * 0.80 * on * step(h * 0.6, u.lit));
        glass += lamp * 0.17 * ink(d.x - px * 0.30) * (1.0 - d.y) * on * step(h * 0.6, u.lit);
        d = disc(p, u.peak - bend, vec2(bend, h * 0.985));
        glass = mix(glass, faint * 0.72, ink(d.x - px * 0.30) * d.y * 0.90 * some * step(h * 0.6, u.peak));
        glass += pale * 0.10 * ink(d.x - px * 0.30) * (1.0 - d.y) * some * step(h * 0.6, u.peak);
        d = disc(p, end - bend, vec2(bend, h * 0.985));
        glass += room * ink(d.x - px * 0.30) * mix(0.07, 0.17, d.y);
        d = disc(p, end - bend * 1.6, vec2(bend * 0.45, h * 0.40));
        glass += room * ink(d.x - px * 0.30) * mix(0.03, 0.20, d.y);
        c = mix(c, vec4(glass, 1.0), ink(tube));
    }
    // The mark, and its light on the glass beside it.
    float mark = box(p, vec2(u.hold - h * 0.10, -h * 1.09), vec2(u.hold + h * 0.10, h * 1.09), h * 0.07), there = step(0.0, u.hold);
    vec3 red = vec3(1.0, 0.16, 0.10) * there * (0.34 * exp(-max(mark, 0.0) / (h * 0.10)) + 0.13 * exp(-max(mark, 0.0) / (h * 0.45)));
    c.rgb += red * c.a;
    light += red;
    vec3 fire = mix(vec3(1.0, 0.420, 0.280), vec3(0.960, 0.300, 0.190), smoothstep(-h * 0.06, 0.0, mark));
    c = mix(c, vec4(fire, 1.0), ink(mark) * there);
    vec3 beside = light * (1.0 - c.a);
    beside += (fract(sin(dot(gl_FragCoord.xy, vec2(12.9898, 78.233))) * 43758.5453) - 0.5) / 255.0 * step(0.004, max(beside.r, beside.b));
    fragColor = vec4(c.rgb + max(beside, 0.0), c.a) * u.qt_Opacity;
}
