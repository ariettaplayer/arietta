#version 440
// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// Behind the landscape: the night, a little violet where it comes from, the more the louder it is.
layout(location = 0) in vec2 at;
layout(location = 0) out vec4 color;
layout(std140, binding = 0) uniform U { vec4 size; vec4 what; vec4 more[12]; } u;
vec3 ground(vec2 p) {
    vec2 far = (p - vec2(0.5, 0.36)) / vec2(0.36, 0.30), near = (p - vec2(0.5, 0.80)) / vec2(0.46, 0.22);
    vec3 night = vec3(0.0008, 0.0008, 0.0016) * (1.0 - 0.45 * smoothstep(0.25, 0.75, length((p - 0.5) * vec2(1.0, 0.8))));
    return night + (0.25 + 0.75 * u.more[1].y) * (vec3(0.0030, 0.0009, 0.0056) * exp(-dot(far, far)) + vec3(0.0034, 0.0009, 0.0018) * exp(-dot(near, near)));
}
void main() { color = vec4(ground(at), 1.0); }
