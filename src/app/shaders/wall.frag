#version 440
// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// The dark wall behind a picture of glass and light (TubeBars.qml and others), a little light falling on it from above. Drawn once.
layout(location = 0) in vec2 qt_TexCoord0;
layout(location = 0) out vec4 fragColor;
layout(std140, binding = 0) uniform buf {
    mat4 qt_Matrix;
    float qt_Opacity;
    vec4 lit;               // the brightest of the light on it
    vec4 dark;              // what it is far from it, and at its foot
    vec4 foot;
    float spread;           // how wide the light falls, of the width
} u;
void main() {
    vec2 p = (qt_TexCoord0 - vec2(0.5, -0.05)) / vec2(u.spread, 0.62);
    float lit = exp(-dot(p, p) * 0.9);
    vec3 c = mix(u.dark.rgb, u.lit.rgb, lit);
    c = mix(c, u.foot.rgb, 0.7 * smoothstep(0.35, 1.0, qt_TexCoord0.y));
    c += (fract(sin(dot(gl_FragCoord.xy, vec2(12.9898, 78.233))) * 43758.5453) - 0.5) / 255.0;
    fragColor = vec4(c, 1.0) * u.qt_Opacity;
}
