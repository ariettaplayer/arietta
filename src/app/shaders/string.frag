#version 440
// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// The light of the strings, their rails, pins and marks (string.vert).
layout(location = 0) in vec4 at;
layout(location = 1) flat in vec4 swing;
layout(location = 2) in vec3 ink;
layout(location = 0) out vec4 color;
void main() {
    vec3 c;
    vec3 pale = mix(ink, vec3(1.0, 0.86, 0.72), 0.30);
    if (at.w < 1.5) {
        float a = swing.x, lens = sin(3.14159265 * at.z), half_ = swing.w * a * mix(pow(lens, 1.35), abs(sin(6.2831853 * at.z)), swing.z);
        float d = abs(at.x), in_ = clamp(half_ - d + 0.5, 0.0, 1.0), t = clamp(d / max(half_, 0.001), 0.0, 1.0);
        // The blur is brightest where the string is slowest to leave; the string itself is a fine line in it.
        float thin = 0.55 + 0.075 * half_, line = clamp(thin - d + 0.5, 0.0, 1.0);
        c = ink * in_ * (0.08 + 0.95 * a) * (1.0 - 0.72 * t * t) * smoothstep(0.0, 1.5, half_);
        c += pale * line * (0.035 + 0.10 * swing.y + 2.3 * a * a) * (0.45 + 0.55 * lens);
    } else if (at.w < 2.5) {
        float d = abs(at.y), lit = 0.30 + 1.1 * swing.x;
        float middle = clamp(1.15 - d, 0.0, 1.0), sides = clamp(1.0 - abs(d - swing.y), 0.0, 1.0);
        c = swing.z < 0.5 ? pale * lit * (0.75 * middle + 0.55 * sides) + ink * 0.009 * (1.0 + 4.0 * swing.x) * clamp(swing.y - d, 0.0, 1.0) : pale * lit * 1.3 * middle;
    } else if (at.w < 3.5) {
        c = mix(ink, vec3(1.0, 0.92, 0.82), 0.55) * (0.9 + 4.5 * swing.x * swing.x) * clamp(swing.y - length(at.xy) + 0.5, 0.0, 1.0);
    } else c = pale * 0.13 * swing.x * clamp(1.0 - abs(at.x), 0.0, 1.0);
    color = vec4(c, 1.0);
}
