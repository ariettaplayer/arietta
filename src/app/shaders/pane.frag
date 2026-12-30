#version 440
// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// A pane of dark glass (GlassPane.qml): its body with the shadow it throws, or (`over`) the light of the room on it, which lies over
// what is behind the glass.
layout(location = 0) in vec2 qt_TexCoord0;
layout(location = 0) out vec4 fragColor;
layout(std140, binding = 0) uniform buf {
    mat4 qt_Matrix;
    float qt_Opacity;
    vec2 size;              // of the item, in pixels
    float margin;           // round the pane, for its shadow
    float corner;
    float over;
} u;
float ink(float d) { return clamp(0.5 - d, 0.0, 1.0); }
float bump(float x, float at, float wide) { float d = (x - at) / wide; return exp(-d * d); }
float box(vec2 p, vec2 a, vec2 b, float r) { vec2 h = (b - a) * 0.5, q = abs(p - (a + b) * 0.5) - h + r; return length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - r; }
void main() {
    vec2 p = qt_TexCoord0 * u.size, a = vec2(u.margin), b = u.size - vec2(u.margin);
    float d = box(p, a, b, u.corner), y = (p.y - a.y) / (b.y - a.y);
    vec4 c;
    if (u.over < 0.5) {
        float shade = 0.50 * (1.0 - smoothstep(-u.margin * 0.4, u.margin * 0.75, box(p, a + vec2(0.0, u.margin * 0.35), b + vec2(0.0, u.margin * 0.35), u.corner)));
        c = vec4(0.0, 0.0, 0.0, shade);
        vec3 body = mix(vec3(0.128, 0.128, 0.143), vec3(0.114, 0.115, 0.122), smoothstep(0.0, 0.3, y));
        c = mix(c, vec4(body, 1.0), ink(d));
    } else {
        // The slanting edge of a window's light, from right of the middle above to left of it below.
        float slant = p.x - mix(a.x + (b.x - a.x) * 0.484, a.x + (b.x - a.x) * 0.350, y);
        float light = 0.026 * (1.0 - smoothstep(-0.75, 0.75, slant)) * smoothstep(-0.2, 0.9, (p.x - a.x) / (b.x - a.x) * 2.2);
        float edge = bump(d, -0.9, 0.85) * (0.105 + 0.05 * bump((p.x - a.x) / (b.x - a.x), 0.45, 0.35));
        float l = (light + edge) * ink(d);
        c = vec4(vec3(l) * vec3(0.98, 1.0, 1.02), 0.0);
    }
    fragColor = c * u.qt_Opacity;
}
