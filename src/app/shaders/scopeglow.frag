#version 440
// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// The light round a line of the oscilloscope (scope.frag, whose values these are), drawn small and spread: it is added to the ground.
layout(location = 0) in vec2 qt_TexCoord0;
layout(location = 0) out vec4 fragColor;
layout(std140, binding = 0) uniform buf {
    mat4 qt_Matrix;
    float qt_Opacity;
    vec2 size;
    vec4 place;
    vec4 ink;
    vec4 core;
    float half_;
    float phase;
    int channel;
    int seen;
} u;
layout(binding = 1) uniform sampler2D rows;
const int POINTS = 500, LINES = 4;

float at(int k) { vec2 t = texelFetch(rows, ivec2(clamp(k, 0, POINTS - 1), u.channel * LINES), 0).rg; return (t.r * 256.0 + t.g) * 255.0 / 65535.0; }
float piece(vec2 p, vec2 a, vec2 b) { vec2 d = b - a; return length(p - a - d * clamp(dot(p - a, d) / dot(d, d), 0.0, 1.0)); }

void main() {
    vec2 p = qt_TexCoord0 * u.size;
    float step_ = (u.place.y - u.place.x) / float(POINTS - 1), x = p.x - u.place.x, d = 1e6;
    int here = clamp(int(floor(x / step_)), 0, POINTS - 1);
    p = vec2(x, p.y - u.place.z);
    // Near by every piece, further off every other one.
    for (int k = here - 4; k < here + 4; ++k)
        if (k >= 0 && k < POINTS - 1) d = min(d, piece(p, vec2(float(k) * step_, at(k) * u.place.w), vec2(float(k + 1) * step_, at(k + 1) * u.place.w)));
    for (int k = here - 20; k < here + 20; k += 2)
        if (k >= 0 && k < POINTS - 2) d = min(d, piece(p, vec2(float(k) * step_, at(k) * u.place.w), vec2(float(k + 2) * step_, at(k + 2) * u.place.w)));
    d = max(0.0, d - u.half_) / u.half_;
    vec3 near = u.ink.rgb * vec3(1.0, 0.75, 0.75);
    vec3 c = near * 0.42 * exp(-d / 1.1) + near * 0.17 * exp(-d / 5.5) + u.ink.rgb * 0.055 * exp(-d / 17.0);
    c *= smoothstep(0.0, 24.0, min(min(qt_TexCoord0.y, 1.0 - qt_TexCoord0.y) * u.size.y + 14.0, 24.0));
    fragColor = vec4(c, 0.0) * u.qt_Opacity;
}
