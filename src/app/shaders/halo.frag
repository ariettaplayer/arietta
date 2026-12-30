#version 440
// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// The light an album's cover throws on what is behind it (CoverHalo.qml), in the colours of its nearest edge. It is added to the ground.
layout(location = 0) in vec2 qt_TexCoord0;
layout(location = 0) out vec4 fragColor;
layout(std140, binding = 0) uniform buf {
    mat4 qt_Matrix;
    float qt_Opacity;
    vec2 size;              // of the item, in pixels
    float margin;           // round the cover
    float bright;
} u;
layout(binding = 1) uniform sampler2D cover;
void main() {
    vec2 p = qt_TexCoord0 * u.size, a = vec2(u.margin), b = u.size - vec2(u.margin), q = clamp(p, a, b);
    float wide = b.x - a.x, d = length(p - q);
    // What shines is the cover near that edge, and some of all of it.
    vec2 uv = clamp((q - a) / (b - a), 0.10, 0.90);
    vec3 c = mix(textureLod(cover, uv, 5.0).rgb, textureLod(cover, vec2(0.5), 9.0).rgb, 0.45);
    float most = max(c.r, max(c.g, c.b));
    c = mix(vec3(dot(c, vec3(0.3, 0.6, 0.1))), c, 1.25) * (0.62 / max(0.30, most));
    // Strongest in the middle of each side, as from a lamp behind it.
    vec2 along = abs((q - (a + b) * 0.5) / (b - a)) * 2.0;
    float side = p.x < a.x || p.x > b.x ? along.y : along.x, middle = exp(-side * side * 1.6);
    float light = (0.46 * exp(-d / (wide * 0.018)) + 0.20 * exp(-d / (wide * 0.062)) + 0.13 * exp(-d / (wide * 0.20))) * (0.30 + 0.70 * middle);
    float px = max(1.0, wide / 700.0);
    light += 1.25 * clamp(px + 0.5 - d, 0.0, 1.0) * step(0.01, d) * (0.20 + 0.80 * middle);
    c = mix(c, vec3(max(c.r, max(c.g, c.b))), 0.45 * clamp(px + 0.5 - d, 0.0, 1.0) * middle);        // (whiter where it is brightest)
    light *= u.bright * (1.0 - smoothstep(u.margin * 0.55, u.margin, d));
    c = max(c, 0.0) * light;
    c += (fract(sin(dot(gl_FragCoord.xy, vec2(12.9898, 78.233))) * 43758.5453) - 0.5) / 255.0 * step(0.004, light);
    fragColor = vec4(max(c, 0.0), 0.0) * u.qt_Opacity;
}
