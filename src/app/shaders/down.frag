#version 440
// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 color;
layout(std140, binding = 0) uniform U { vec4 texel; vec4 flip; } u;
layout(binding = 1) uniform sampler2D from;
void main() {
    vec2 t = u.texel.xy;
    vec3 c = texture(from, uv).rgb * 4.0;
    c += texture(from, uv + vec2(-t.x, -t.y)).rgb + texture(from, uv + vec2(t.x, -t.y)).rgb + texture(from, uv + vec2(-t.x, t.y)).rgb + texture(from, uv + vec2(t.x, t.y)).rgb;
    color = vec4(c / 8.0, 1.0);
}
