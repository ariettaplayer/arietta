#version 440
// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// The light of the constellation (star.vert).
layout(location = 0) in vec4 at;
layout(location = 1) in vec4 ink;
layout(location = 0) out vec4 color;
layout(std140, binding = 0) uniform U { vec4 size; vec4 what; vec4 more[12]; } u;
void main() {
    vec3 c;
    int layer = int(u.what.x + 0.5);
    if (layer == 1 || layer == 3) c = ink.rgb * ink.a * clamp(at.z + 0.5 - abs(at.y), 0.0, 1.0);
    else if (layer == 2) c = ink.rgb * ink.a * (0.003 + 0.016 * at.x * at.x);
    else if (layer == 4) {
        float d = length(at.xy), g = ink.a, fine = max(u.more[0].x / 1440.0, 0.55), ray = 0.110 * u.more[0].x * g * g;
        float dot_ = clamp(at.z - d + 0.5, 0.0, 1.0);
        c = dot_ * mix(vec3(0.115, 0.135, 0.165) * mix(vec3(1.35, 0.95, 0.60), vec3(1.0), clamp(ink.b, 0.0, 1.0)), mix(ink.rgb, vec3(1.0, 0.97, 0.93), 0.72) * (0.4 + 2.4 * g), smoothstep(0.02, 0.25, g));
        float halo = d / (0.058 * u.more[0].x * g + 1.0);
        c += ink.rgb * 1.5 * g * g * g * pow(max(0.0, 1.0 - halo), 3.0);
        // (Four fine rays, the longer the louder.)
        vec2 a = abs(at.xy);
        float cross_ = clamp(1.0 - a.y / fine, 0.0, 1.0) * pow(max(0.0, 1.0 - a.x / max(ray, 1.0)), 2.0) + clamp(1.0 - a.x / fine, 0.0, 1.0) * pow(max(0.0, 1.0 - a.y / max(ray, 1.0)), 2.0);
        c += mix(ink.rgb, vec3(1.0), 0.25) * 2.4 * g * cross_;
    } else c = ink.rgb * ink.a * 0.55 * clamp(1.6 * max(u.more[0].x / 1440.0, 0.55) * 0.5 + 0.5 - abs(length(at.xy) - at.z), 0.0, 1.0);
    color = vec4(c, 1.0);
}
