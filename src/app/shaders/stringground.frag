#version 440
// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// Behind the strings: the night, warm where the low ones are and cool where the high ones are, and a few lines to measure by.
layout(location = 0) in vec2 at;
layout(location = 0) out vec4 color;
layout(std140, binding = 0) uniform U { vec4 size; vec4 what; vec4 more[12]; } u;
void main() {
    vec2 p = (at - u.more[0].xy) / u.more[0].zw;
    float middle = exp(-pow((p.y - 0.58) / 0.42, 2.0));
    vec3 c = mix(vec3(0.0022, 0.0006, 0.0007), vec3(0.0005, 0.0008, 0.0016), smoothstep(0.05, 0.95, p.x)) * (0.45 + 0.55 * middle);
    float n = (p.y - 0.080) / 0.0842, off = abs(n - round(n)) * 0.0842 * u.more[0].w * u.size.y;
    if (round(n) >= 0.0 && round(n) <= 9.0) c += vec3(0.0120, 0.0110, 0.0100) * clamp(1.0 - off, 0.0, 1.0);
    color = vec4(c, 1.0);
}
