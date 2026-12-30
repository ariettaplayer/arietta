#version 440
// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// Soundstage's glow, before it is spread: each band as long as its line is, brighter round its middle, and what hit just now on the
// scale below. (The lines themselves are drawn in stageshow.frag.)
layout(location = 0) in vec2 at;
layout(location = 0) out vec4 color;
layout(std140, binding = 0) uniform U { vec4 size; vec4 level; vec4 sides; vec4 more; vec4 rise; vec4 quick; vec4 left[15]; vec4 right[15]; vec4 trail[30]; vec4 last[10]; vec4 stage[60]; vec4 width[30]; vec4 plot; vec4 keys[12]; } u;
// The colour of a pitch, in hertz.
vec3 ink(float hz) {
    const float of[8] = float[](20.0, 70.0, 180.0, 450.0, 1200.0, 3500.0, 9000.0, 24000.0);
    const vec3 is[8] = vec3[](vec3(1.0, 0.455, 0.369), vec3(1.0, 0.510, 0.216), vec3(1.0, 0.706, 0.243), vec3(1.0, 0.890, 0.565),
                              vec3(0.329, 1.0, 0.816), vec3(0.141, 0.875, 1.0), vec3(0.325, 0.604, 1.0), vec3(0.682, 0.541, 1.0));
    int k = 0;
    while (k < 6 && hz > of[k + 1]) ++k;
    return mix(is[k], is[k + 1], smoothstep(0.0, 1.0, log(hz / of[k]) / log(of[k + 1] / of[k])));
}
// How much of a pixel lies within `half_of` of the middle, `off` from which it is.
float within(float half_of, float off, float pixel) { return clamp((half_of - abs(off)) / pixel + 0.5, 0.0, 1.0); }
void main() {
    // In the units of a plot of 1376 by 768 (city_light.h), and what is below it in those of its own room of 84.
    vec2 pixel = vec2(1376.0, 768.0) / (u.plot.zw * u.size.xy);
    float x = (at.x - u.plot.x) / u.plot.z * 1376.0 - 688.0, f = (1.0 - (at.y - u.plot.y) / u.plot.w) * 120.0;
    vec3 c = vec3(0.0);
    if (f >= 0.0 && f < 120.0) {
        int i = int(f);
        vec4 pair = u.stage[i / 2];
        vec2 band = i % 2 == 0 ? pair.xy : pair.zw;
        float s = band.y, off = x - 688.0 * band.x;
        if (s >= 0.01) c = ink(20.0 * exp((float(i) + 0.5) / 120.0 / u.more.z)) * max(s * (0.38 + 0.62 * s) * within(26.0 + 452.0 * u.width[i / 4][i % 4], off, pixel.x), min(1.0, 1.23 * s) * within(32.0, off, pixel.x));
    }
    color = vec4(c, 1.0);
}
