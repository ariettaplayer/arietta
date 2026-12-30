#version 440
// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// A channel's line on the oscilloscope (ScopeLines.qml): 500 points joined, as thick everywhere, over what it was before.
layout(location = 0) in vec2 qt_TexCoord0;
layout(location = 0) out vec4 fragColor;
layout(std140, binding = 0) uniform buf {
    mat4 qt_Matrix;
    float qt_Opacity;
    vec2 size;              // of the item, in pixels
    vec4 place;             // the left and right end of the line, the top of its part of the picture and how high that is
    vec4 ink;               // its colour, and what it is in the middle, where it is brightest
    vec4 core;
    float half_;            // half of what it is thick
    float phase;            // how far the time is on to the next of the lines before
    int channel;
    int seen;               // how many lines there are, the one of now with them
} u;
layout(binding = 1) uniform sampler2D rows;       // sound_rows.h: four lines for each channel, the one of now first
const int POINTS = 500, LINES = 4;

float at(int k, int row) { vec2 t = texelFetch(rows, ivec2(k, u.channel * LINES + row), 0).rg; return (t.r * 256.0 + t.g) * 255.0 / 65535.0; }
float piece(vec2 p, vec2 a, vec2 b) { vec2 d = b - a; return length(p - a - d * clamp(dot(p - a, d) / dot(d, d), 0.0, 1.0)); }
// How far p is from a line, looked for no further than `far` to either side.
float away(vec2 p, int row, float far) {
    float step_ = (u.place.y - u.place.x) / float(POINTS - 1), x = p.x - u.place.x;
    int first = max(0, int(floor((x - far) / step_))), last = min(POINTS - 2, int(floor((x + far) / step_)));
    last = min(last, first + 15);
    float d = 1e6;
    vec2 a = vec2(float(first) * step_, at(first, row) * u.place.w);
    p = vec2(x, p.y - u.place.z);
    for (int k = first; k <= last; ++k) {
        vec2 b = vec2(float(k + 1) * step_, at(k + 1, row) * u.place.w);
        d = min(d, piece(p, a, b));
        a = b;
    }
    return d;
}

void main() {
    vec2 p = qt_TexCoord0 * u.size;
    vec4 c = vec4(0.0);
    // Before: thinner and fainter the longer ago, and gone when the next is there. (The newest of them parts from the line of now.)
    for (int row = min(u.seen, LINES) - 1; row >= 1; --row) {
        float age = (float(row) - 1.0 + u.phase) / float(LINES - 1), thin = u.half_ * 0.56;
        float on = clamp(thin + 0.5 - away(p, row, thin + 1.0), 0.0, 1.0) * 0.72 * (1.0 - age);
        c = mix(c, vec4(mix(u.ink.rgb, vec3(0.80), 0.30), 1.0), on);
    }
    float d = away(p, 0, u.half_ + 1.0), on = clamp(u.half_ + 0.5 - d, 0.0, 1.0);
    c = mix(c, vec4(mix(mix(u.ink.rgb, u.core.rgb, 0.45), u.core.rgb, (1.0 - smoothstep(0.45, 1.0, d / u.half_))), 1.0), on);
    fragColor = vec4(c.rgb, c.a) * u.qt_Opacity;
}
