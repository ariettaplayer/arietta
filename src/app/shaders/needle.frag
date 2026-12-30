#version 440
// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// What moves of a VU meter (VuMeters.qml): the needle, a thread of light, with what it lights on the glass, and the lamp for peaks.
// In the units of meter.frag, of the left meter. Light is added to what lies under it; only the needle itself covers.
layout(location = 0) in vec2 qt_TexCoord0;
layout(location = 0) out vec4 fragColor;
layout(std140, binding = 0) uniform buf {
    mat4 qt_Matrix;
    float qt_Opacity;
    float unit;             // pixels to a unit
    vec2 size;              // of the item, in pixels: from (110, 349) on
    float angle;            // of the needle, from upright, clockwise
    float lamp;             // 0..1
    float aside;            // where the meter is in the picture, from the left one's place
    float plated;           // 1: the glass is a picture (meter.frag)
} u;
layout(binding = 1) uniform sampler2D plate;
const vec2 PIVOT = vec2(653.0, 1022.0), HUB = vec2(651.0, 1091.0), LAMP = vec2(1095.0, 1017.0);
float ink(float d) { return clamp(0.5 - d * u.unit, 0.0, 1.0); }
float bump(float x, float at, float wide) { float d = (x - at) / wide; return exp(-d * d); }
float box(vec2 p, vec2 a, vec2 b, float r) { vec2 h = (b - a) * 0.5, q = abs(p - (a + b) * 0.5) - h + r; return length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - r; }
void main() {
    vec2 p = vec2(110.0, 349.0) + qt_TexCoord0 * u.size / u.unit, v = p - PIVOT;
    float s = sin(u.angle), k = cos(u.angle);
    float up = v.x * s - v.y * k, off = v.x * k + v.y * s;            // along it, and beside it
    const float tip = 547.0;
    float outer = box(p, vec2(110.0, 349.0), vec2(1188.0, 1106.0), 40.0), inner = box(p, vec2(139.0, 379.0), vec2(1160.0, 1076.0), 25.0);
    float hub = length(p - HUB), open = ink(196.0 - hub);              // (0 on the cover of its bearing)
    // What the glass throws back of the room, over all that lies behind it.
    vec3 seen = texture(plate, (p + vec2(u.aside, 0.0)) / vec2(2576.0, 1449.0)).rgb * u.plated;
    vec3 back = max(seen - vec3(0.105, 0.110, 0.135), 0.0);
    float bent = dot(back, vec3(0.3, 0.5, 0.2)) * 2.2;                 // (much of it: an edge of the glass, which catches light)
    float d = length(vec2(off, max(max(up - tip, -up), 0.0)));
    float near = 1.0 - clamp(up / tip, 0.0, 1.0);                      // brightest where it comes out
    vec3 orange = vec3(1.0, 0.50, 0.16);
    vec3 light = orange * (0.42 * exp(-d / 5.5) + (0.10 + 0.20 * near) * exp(-d / 26.0)) * open;
    // The pool of light at its foot, and what of it the collar catches.
    vec2 foot = PIVOT + vec2(s, -k) * 128.0;
    float away = length((p - foot) * vec2(1.0, 1.15));
    light += vec3(0.62, 0.30, 0.10) * (0.30 * exp(-away * away / (2.0 * 78.0 * 78.0)) + 0.16 * exp(-away / 120.0)) * open;
    light += vec3(1.0, 0.72, 0.42) * mix(0.75 * ink(abs(hub - 214.0) - 1.2), bent * (1.0 - smoothstep(218.0, 232.0, hub)), u.plated) * exp(-away / 26.0);
    // Its double in the thickness of the glass.
    light += vec3(0.50, 0.24, 0.11) * 0.34 * ink(abs(off - 9.5) - 5.0) * step(0.0, up) * ink(up - tip + 3.0) * open;
    // Where it points, the upper edge of the glass lights up.
    vec2 on = vec2(PIVOT.x + (PIVOT.y - 379.0) * s / max(k, 0.3), 379.0);
    light += vec3(1.0, 0.66, 0.34) * bump(p.x, on.x, 46.0) * (1.0 - smoothstep(384.0, 412.0, p.y)) * (mix(0.75 * ink(abs(inner) - 1.4) + 0.45 * ink(abs(outer + 1.6) - 1.2), bent, u.plated) + 0.12 * exp(-abs(inner) / 8.0));
    // The lamp.
    float l = length(p - LAMP);
    vec3 red = vec3(1.0, 0.14, 0.08);
    float bulb = ink(l - 16.0);
    light += red * u.lamp * (0.60 * exp(-max(l - 16.0, 0.0) / 9.0) + 0.22 * exp(-max(l - 16.0, 0.0) / 34.0)) * (1.0 - bulb);
    float rims = mix(ink(abs(inner) - 1.6) + 0.8 * ink(abs(outer + 1.6) - 1.2), bent * smoothstep(-22.0, -6.0, inner), u.plated) + 0.20 * exp(-abs(inner) / 9.0);
    light += red * u.lamp * rims * (step(1120.0, p.x) * bump(p.y, 1006.0, 46.0) + step(1060.0, p.y) * bump(p.x, 1095.0, 46.0));
    light *= ink(outer);

    float core = ink(d - 2.9) * ink(up - tip) * open;
    vec3 thread = mix(vec3(1.0, 0.80, 0.50), vec3(1.0, 0.90, 0.68), exp(-off * off / 3.0));
    vec3 dark = vec3(0.205, 0.045, 0.035) * (1.0 - 0.35 * smoothstep(4.0, 16.0, l)) + 0.10 * exp(-dot(p - LAMP + vec2(4.0, 6.0), p - LAMP + vec2(4.0, 6.0)) / 26.0);
    vec3 lit = mix(vec3(1.0, 0.27, 0.19), vec3(1.0, 0.56, 0.42), exp(-l * l / 90.0));
    vec4 c = vec4(light, 0.0);
    // (The picture has the lamp too, of dark glass: it is red, and lit it is all light.)
    c = mix(c, mix(vec4(mix(dark, lit, u.lamp), 1.0), vec4(lit * u.lamp + vec3(0.13, 0.012, 0.008) * (1.0 - u.lamp), u.lamp), u.plated), bulb);
    c = mix(c, vec4(thread + back * 0.8, 1.0), core);
    c.rgb += (fract(sin(dot(gl_FragCoord.xy, vec2(12.9898, 78.233))) * 43758.5453) - 0.5) / 255.0 * step(0.004, c.r);
    fragColor = c * u.qt_Opacity;
}
