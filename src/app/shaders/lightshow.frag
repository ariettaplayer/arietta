#version 440
// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// A picture made of light (light_scene.h) as it is seen: what shines and the glow round it, brought to what a screen shows.
layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 color;
layout(std140, binding = 0) uniform U { vec4 texel; vec4 flip; } u;          // (texel: ..., how much glow, how much light; flip.y: laid over what is under it)
layout(binding = 1) uniform sampler2D sharp;
layout(binding = 2) uniform sampler2D glow;
float hash(vec2 p) { return fract(sin(dot(p, vec2(127.1, 311.7))) * 43758.5453); }
void main() {
    vec3 c = texture(sharp, uv).rgb + texture(glow, uv).rgb * u.texel.z;
    c = pow(1.0 - exp(-u.texel.w * max(c, vec3(0.0))), vec3(1.0 / 2.2));
    float n = (hash(gl_FragCoord.xy) - 0.5) / 255.0;
    color = u.flip.y > 0.5 ? vec4(c, 0.0) : vec4(c + n, 1.0);
}
