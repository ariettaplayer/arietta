#version 440
// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// Soundstage: each band one straight line at its pitch, as long as it is wide in stereo, and its pale pointed middle where it is heard
// from left to right. Black between them. The colours are put one over another as they are written, not as light.
layout(location = 0) in vec2 at;
layout(location = 0) out vec4 color;
layout(std140, binding = 0) uniform U { vec4 size; vec4 level; vec4 sides; vec4 more; vec4 rise; vec4 quick; vec4 left[15]; vec4 right[15]; vec4 trail[30]; vec4 last[10]; vec4 stage[60]; vec4 width[30]; vec4 plot; vec4 keys[12]; } u;
layout(binding = 2) uniform sampler2D glow;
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
float hash(vec2 p) { return fract(sin(dot(p, vec2(127.1, 311.7))) * 43758.5453); }
vec2 there(vec2 p) { return vec2(p.x, u.size.z > 0.5 ? 1.0 - p.y : p.y); }
// A pointed shape, `half_of` across and `tall` up from its middle.
float pointed(vec2 half_of, vec2 off, float pixel) { return clamp((half_of.y * (1.0 - abs(off.x) / half_of.x) - abs(off.y)) / pixel + 0.5, 0.0, 1.0) * step(abs(off.x), half_of.x); }
// How much of what is `off` from a stretch of `half_of` to either side reaches there, blurred by `by`.
float blurred(float half_of, float off, float by) { vec2 t = clamp(vec2(off + half_of, off - half_of) / (by * 1.7), -1.0, 1.0); t = t * (1.5 - 0.5 * t * t); return 0.5 * (t.x - t.y); }
vec2 band(int i) { vec4 v = u.stage[i / 2]; return i % 2 == 0 ? v.xy : v.zw; }
void main() {
    // (As in stage.frag.)
    vec2 pixel = vec2(1376.0, 768.0) / (u.plot.zw * u.size.xy);
    float x = (at.x - u.plot.x) / u.plot.z * 1376.0 - 688.0, f = (1.0 - (at.y - u.plot.y) / u.plot.w) * 120.0;
    float below = 1.0 - u.plot.y - u.plot.w, y = (at.y - u.plot.y - u.plot.w) / below * 84.0, high = 84.0 / (below * u.size.y);
    vec3 c = mix(vec3(0.027, 0.043, 0.082), vec3(0.059, 0.051, 0.078), at.y);
    // The lines: the two channels, half way to them and the middle; the pitches; and below a mark for every ten.
    float line = 0.0;
    if (f >= 0.0 && f <= 120.0) {
        for (int k = -2; k <= 2; ++k) line = max(line, (k == 0 ? 0.13 : 0.08) * within(0.5 * pixel.x, x - 344.0 * float(k), pixel.x));
        const float hz[11] = float[](20.0, 50.0, 100.0, 200.0, 500.0, 1000.0, 2000.0, 5000.0, 10000.0, 20000.0, 40000.0);
        for (int k = 0; k < 11; ++k)
            if (hz[k] <= u.more.w * 1.001) line = max(line, (abs(x) <= 688.0 ? 0.07 : abs(x) <= 700.0 ? 0.42 : 0.0) * within(0.5 * pixel.y, (f / 120.0 - log(hz[k] / 20.0) * u.more.z) * 768.0, pixel.y));
    } else if (f < 0.0 && abs(x) <= 689.0) {
        float ten = round(x / 68.8);
        bool half_way = mod(ten, 5.0) == 0.0;
        line = (half_way ? 0.55 : 0.36) * within(0.5 * pixel.x, x - 68.8 * ten, pixel.x) * within(half_way ? 4.5 : 2.0, y - (half_way ? 22.5 : 20.0), high);
    }
    c = mix(c, vec3(0.616, 0.675, 0.800), line);
    // The glow: wide, and close round each.
    vec3 near = vec3(0.0);
    int here = int(floor(f));
    for (int i = max(0, here - 3); i <= min(119, here + 3); ++i) {
        vec2 b = band(i);
        if (b.y < 0.01) continue;
        float s = b.y, off = x - 688.0 * b.x, wide = 26.0 + 452.0 * u.width[i / 4][i % 4];
        near += ink(20.0 * exp((float(i) + 0.5) / 120.0 / u.more.z)) * blurred(3.2, (f - float(i) - 0.5) * 6.4, 7.0) * max(s * (0.38 + 0.62 * s) * blurred(wide, off, 12.0), min(1.0, 1.23 * s) * blurred(32.0, off, 12.0));
    }
    vec3 far = min(texture(glow, there(at)).rgb * u.rise.z, 1.0) * 0.86;
    c = c * (1.0 - max(far.r, max(far.g, far.b))) + far;
    near = min(near, 1.0) * 0.78;
    c = c * (1.0 - max(near.r, max(near.g, near.b))) + near;
    // The line of the band this is in, and its middle.
    if (here >= 0 && here < 120) {
        vec2 b = band(here);
        if (b.y >= 0.01) {
            float s = b.y, a = pow(s, 0.69), wide = 26.0 + 452.0 * u.width[here / 4][here % 4];
            vec2 off = vec2(x - 688.0 * b.x, (f - float(here) - 0.5) * 6.4);
            vec3 of = ink(20.0 * exp((float(here) + 0.5) / 120.0 / u.more.z));
            float out_of = clamp(3.0 * (s - 0.5 * ((here > 0 ? band(here - 1).y : 0.0) + (here < 119 ? band(here + 1).y : 0.0))), 0.0, 1.0);
            c = mix(c, of, 0.22 * a * pointed(vec2(wide, 3.2), off, pixel.y));
            c = mix(c, of, a * mix(1.0, 0.55, min(abs(off.x) / wide, 1.0)) * within(wide, off.x, pixel.x) * within(max(0.65, 0.45 * pixel.y), off.y, pixel.y));
            c = mix(c, mix(of, vec3(1.0), 0.32 + 0.68 * s), a * pointed(vec2(26.0, mix(1.95, 3.2, out_of)), off, pixel.y));
        }
    }
    color = vec4(c + (hash(gl_FragCoord.xy) - 0.5) / 255.0, 1.0);
}
