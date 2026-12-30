#version 440
// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// The spectrum of the left channel up from the middle and the right one's down (SpectrumContours.qml): a bright line at what it is
// now, a thin one at the highest it has been lately, and within it what it was before, each a step nearer to the middle.
layout(location = 0) in vec2 qt_TexCoord0;
layout(location = 0) out vec4 fragColor;
layout(std140, binding = 0) uniform buf {
    mat4 qt_Matrix;
    float qt_Opacity;
    vec2 size;              // of the item, in pixels
    vec4 place;             // the left and right end of the axis, the middle line, and how high a full scale is
    vec4 up;                // the colours of the left channel and of the right
    vec4 down;
    float phase;            // how far the time is on to the next of those before
    int seen;               // how many rows there are of each channel
} u;
layout(binding = 1) uniform sampler2D rows;       // sound_rows.h: now, the highest, and fourteen before
const int BANDS = 120, ROWS = 16;

float at(int k, int row) { vec2 t = texelFetch(rows, ivec2(clamp(k, 0, BANDS - 1), row), 0).rg; return (t.r * 256.0 + t.g) * 255.0 / 65535.0; }
// The height of a curve at x (in bands), smooth through its points, and how steep it is there.
vec2 curve(float x, int row) {
    int k = int(floor(x));
    float f = x - float(k), a = at(k - 1, row), b = at(k, row), c = at(k + 1, row), d = at(k + 2, row);
    float p = (c - a) * 0.5, q = (d - b) * 0.5, e = 2.0 * (b - c) + p + q, g = 3.0 * (c - b) - 2.0 * p - q;
    return vec2(max(0.0, ((e * f + g) * f + p) * f + b), (3.0 * e * f + 2.0 * g) * f + p);
}

void main() {
    vec2 p = qt_TexCoord0 * u.size;
    float band = (u.place.y - u.place.x) / float(BANDS - 1), x = (p.x - u.place.x) / band, y = u.place.z - p.y;
    int first = y >= 0.0 ? 0 : ROWS;
    vec3 ink = y >= 0.0 ? u.up.rgb : u.down.rgb;
    y = abs(y);
    float ends = clamp(p.x - u.place.x + 0.5, 0.0, 1.0) * clamp(u.place.y - p.x + 0.5, 0.0, 1.0), fine = max(1.0, u.place.w / 260.0);
    float beyond = max(max(u.place.x - p.x, p.x - u.place.y), 0.0);
    x = clamp(x, 0.0, float(BANDS - 1));
    vec4 c = vec4(0.0);

    vec2 now = curve(x, first);
    float high = now.x * u.place.w, d = (y - high) / sqrt(1.0 + pow(now.y * u.place.w / band, 2.0));
    // Within: light that is less towards the middle.
    float in_it = clamp(0.5 - (y - high), 0.0, 1.0) * ends, up = high > 1.0 ? clamp(y / high, 0.0, 1.0) : 0.0;
    c = vec4(ink, 1.0) * in_it * (0.055 + 0.34 * up * up * up) * smoothstep(0.0, 6.0, high);
    // What it was: a moment is drawn as it was, only lower, one step for each that has come since.
    float lines = 0.0;
    for (int row = min(u.seen, ROWS) - 1; row >= 2; --row) {
        float age = (float(row) - 2.0 + u.phase) / float(ROWS - 2), low = 1.0 - age;
        vec2 was = curve(x, first + row) * low;
        float off = abs(y - was.x * u.place.w) / sqrt(1.0 + pow(was.y * u.place.w / band, 2.0));
        lines = max(lines, clamp(fine * 0.42 + 0.5 - off, 0.0, 1.0) * (0.22 + 0.58 * low) * smoothstep(0.0, 0.08, age) * (1.0 - smoothstep(0.88, 1.0, age)));
    }
    c = mix(c, vec4(mix(ink, vec3(1.0), 0.12), 1.0), lines * ends * smoothstep(0.0, 8.0, high) * clamp(u.place.w / 150.0, 0.30, 1.0));
    vec2 most = curve(x, first + 1);
    float over = abs(y - most.x * u.place.w) / sqrt(1.0 + pow(most.y * u.place.w / band, 2.0));
    c = mix(c, vec4(ink, 1.0), clamp(fine * 0.42 + 0.5 - over, 0.0, 1.0) * 0.62 * ends * smoothstep(0.0, 4.0, (most.x - now.x) * u.place.w));
    // The line of now, and its light.
    float away = 1e6, step_ = fine * 9.0;
    vec2 from = vec2(-3.0 * step_, curve(clamp(x - 3.0 * step_ / band, 0.0, float(BANDS - 1)), first).x * u.place.w - y);
    for (int i = -2; i <= 3; ++i) {
        vec2 to = vec2(float(i) * step_, curve(clamp(x + float(i) * step_ / band, 0.0, float(BANDS - 1)), first).x * u.place.w - y), v = to - from;
        away = min(away, length(from + v * clamp(-dot(from, v) / dot(v, v), 0.0, 1.0)));
        from = to;
    }
    away = length(vec2(beyond, max(away - fine * 0.7, 0.0)));
    vec3 light = ink * (0.40 * exp(-away / (fine * 2.2)) + 0.19 * exp(-away / (fine * 12.0))) * smoothstep(-1.0, 4.0, high);
    c.rgb += light * (1.0 - 0.5 * in_it);
    c = mix(c, vec4(mix(ink, vec3(1.0, 0.99, 0.97), 0.60), 1.0), clamp(fine * 1.25 + 0.5 - abs(d), 0.0, 1.0) * ends);
    fragColor = c * u.qt_Opacity;
}
