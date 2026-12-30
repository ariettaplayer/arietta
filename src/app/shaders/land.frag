#version 440
// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// What each part of the landscape (land.vert) shines with.
layout(location = 0) in vec2 across;
layout(location = 1) in vec4 light;
layout(location = 2) in vec2 at;
layout(location = 0) out vec4 color;
layout(std140, binding = 0) uniform U { vec4 size; vec4 what; vec4 more[12]; } u;
vec3 ground(vec2 p) {                      // (as in landground.frag)
    vec2 far = (p - vec2(0.5, 0.36)) / vec2(0.36, 0.30), near = (p - vec2(0.5, 0.80)) / vec2(0.46, 0.22);
    vec3 night = vec3(0.0008, 0.0008, 0.0016) * (1.0 - 0.45 * smoothstep(0.25, 0.75, length((p - 0.5) * vec2(1.0, 0.8))));
    return night + (0.25 + 0.75 * u.more[1].y) * (vec3(0.0030, 0.0009, 0.0056) * exp(-dot(far, far)) + vec3(0.0034, 0.0009, 0.0018) * exp(-dot(near, near)));
}
void main() {
    int layer = int(u.what.x + 0.5);
    if (layer == 1) color = vec4(mix(ground(at), vec3(0.0012, 0.0008, 0.0022) + 0.013 * light.rgb, light.a), 1.0);
    else if (layer == 2) {
        float d = length(across) * light.a;
        color = vec4(light.rgb * clamp(light.a - 0.25 - d, 0.0, 1.0), 1.0);
    } else if (layer == 3) color = vec4(light.rgb * 0.050 * exp(-3.0 * across.y) * (1.0 - smoothstep(0.55, 1.0, across.y)) * smoothstep(0.0, 0.08, light.a), 1.0);
    else {
        float d = abs(across.y) * light.a, thick = light.a * 0.34;
        color = vec4(vec3(3.4, 1.95, 0.70) * clamp(thick - d + 0.5, 0.0, 1.0) + vec3(0.8, 0.22, 0.03) * exp(-6.0 * across.y * across.y) * (1.0 - across.y * across.y), 1.0);
    }
}
