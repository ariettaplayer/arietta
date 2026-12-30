#version 440
// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// What does not move of the two VU meters (VuMeters.qml): the panel, the glass and the scales. Drawn once for each size.
// All of it is measured in the units of the drawing, 2576 by 1449; the panel goes on beyond that.
layout(location = 0) in vec2 qt_TexCoord0;
layout(location = 0) out vec4 fragColor;
layout(std140, binding = 0) uniform buf {
    mat4 qt_Matrix;
    float qt_Opacity;
    float unit;             // pixels to a unit
    vec2 size;              // of the item, in pixels
    vec2 origin;            // where the drawing's corner is on it
    float plated;           // 1: the panel and its glass are a picture; 0: drawn here
} u;
layout(binding = 1) uniform sampler2D plate;

// The picture of the panel, which goes on beyond its edges as its own mirror image: above as far as the joint across it and back,
// so that the plates repeat, below likewise, at the sides within the bare strip. Never the glass.
float fold(float x, float wide) { return wide - abs(mod(x, 2.0 * wide) - wide); }
vec3 pictured(vec2 p) {
    float dim = 1.0;
    if (p.y < 0.0) dim = 1.0 / (1.0 + p.y * p.y / 90000.0), p.y = fold(-p.y, 237.0);
    if (p.y > 1449.0) p.y = 1449.0 - fold(p.y - 1449.0, 212.0);
    if (p.x < 0.0) p.x = fold(-p.x, 60.0);
    if (p.x > 2576.0) p.x = 2576.0 - fold(p.x - 2576.0, 60.0);
    return texture(plate, p / vec2(2576.0, 1449.0)).rgb * mix(0.45, 1.0, dim);
}

const float PI = 3.14159265;
const vec2 PIVOT = vec2(653.0, 1022.0);        // of the left needle; the right one is ASIDE further on
const vec2 HUB = vec2(651.0, 1091.0);
const float ASIDE = 1277.0;

float line(vec2 p, vec2 a, vec2 b) { vec2 d = b - a; return length(p - a - d * clamp(dot(p - a, d) / dot(d, d), 0.0, 1.0)); }
float box(vec2 p, vec2 a, vec2 b, float r) { vec2 h = (b - a) * 0.5, q = abs(p - (a + b) * 0.5) - h + r; return length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - r; }
float grain(vec2 p) { return fract(sin(dot(floor(p), vec2(127.1, 311.7))) * 43758.5453); }
float noise(vec2 p) {
    vec2 i = floor(p), f = fract(p);
    f = f * f * (3.0 - 2.0 * f);
    return mix(mix(grain(i), grain(i + vec2(1, 0)), f.x), mix(grain(i + vec2(0, 1)), grain(i + vec2(1, 1)), f.x), f.y);
}
float ink(float d) { return clamp(0.5 - d * u.unit, 0.0, 1.0); }              // of a shape this far inside its edge
float bump(float x, float at, float wide) { float d = (x - at) / wide; return exp(-d * d); }

// The joints between the plates, the same on both sides of the middle.
float joints(vec2 p) {
    float x = abs(p.x - 1288.0);
    float d = line(vec2(x, p.y), vec2(799.0 + 400.0, -400.0), vec2(799.0, 0.0));
    vec2 q = vec2(x, p.y);
    d = min(d, line(q, vec2(799.0, 0.0), vec2(669.0, 128.0)));
    d = min(d, line(q, vec2(669.0, 128.0), vec2(574.0, 219.0)));
    d = min(d, line(q, vec2(574.0, 219.0), vec2(553.0, 232.0)));
    d = min(d, line(q, vec2(553.0, 232.0), vec2(528.0, 238.0)));
    d = min(d, line(q, vec2(528.0, 238.0), vec2(0.0, 238.0)));
    d = min(d, line(q, vec2(669.0, 128.0), vec2(763.0, 219.0)));
    d = min(d, line(q, vec2(763.0, 219.0), vec2(782.0, 232.0)));
    d = min(d, line(q, vec2(782.0, 232.0), vec2(805.0, 238.0)));
    d = min(d, line(q, vec2(805.0, 238.0), vec2(9000.0, 238.0)));
    d = min(d, line(q, vec2(0.0, 238.0), vec2(0.0, 1236.0)));
    d = min(d, line(q, vec2(0.0, 1236.0), vec2(512.0, 1236.0)));
    d = min(d, line(q, vec2(512.0, 1236.0), vec2(538.0, 1241.0)));
    d = min(d, line(q, vec2(538.0, 1241.0), vec2(560.0, 1254.0)));
    d = min(d, line(q, vec2(560.0, 1254.0), vec2(1260.0, 1954.0)));
    return d;
}

vec3 panel(vec2 p) {
    vec2 of = (p - vec2(1470.0, -70.0)) / vec2(1060.0, 400.0);
    float lit = 1.0 / (1.0 + 1.7 * dot(of, of));
    vec3 c = mix(vec3(0.036, 0.047, 0.060), vec3(0.205, 0.228, 0.252), lit * lit);
    c += vec3(0.020, 0.021, 0.026) * bump(p.y, 1330.0, 160.0) * bump(p.x, 1288.0, 800.0);
    c += vec3(0.096, 0.098, 0.106) * bump(p.x, 1290.0, 640.0) * (1.0 - smoothstep(250.0, 1330.0, p.y)) + vec3(0.022, 0.026, 0.030) * (1.0 - smoothstep(0.0, 900.0, p.y));
    // Painted metal: a grain one feels more than sees.
    float n = noise(p * 0.42) * 0.6 + noise(p * 0.21 + 40.0) * 0.4, m = noise((p + vec2(-1.2, -1.6)) * 0.42) * 0.6 + noise((p + vec2(-1.2, -1.6)) * 0.21 + 40.0) * 0.4;
    c *= 1.0 + 0.26 * (n - m);
    // A joint is dark, with light on the edge that faces up.
    float d = joints(p), below = joints(p - vec2(0.8, 3.4)), above = joints(p + vec2(0.0, 3.0));
    c = mix(c, c * 0.72, exp(-d * d / 60.0));
    c = mix(c, vec3(0.012, 0.014, 0.018), ink(d - 2.3));
    c += (vec3(0.17, 0.19, 0.21) * (0.25 + 0.9 * lit)) * ink(below - 1.0) * (1.0 - ink(d - 2.3));
    return c;
}

// How bright a glass edge is at p: it catches the light of the room here and there.
float shine(vec2 p) {
    float a = 0.16 + 0.60 * (1.0 - smoothstep(0.0, 300.0, min(length(p - vec2(118.0, 360.0)), length(p - vec2(1180.0, 360.0)))));
    a += 0.30 * bump(p.x, 900.0, 260.0) * step(p.y, 420.0) + 0.40 * bump(p.y, 1060.0, 110.0) * step(500.0, p.x);
    a += 0.40 * noise(p * vec2(0.017, 0.023)) - 0.08;
    return a;
}
// What it takes from the scale: warm beside the figures, red at their end.
vec3 taken(vec2 p, float side) {
    vec3 warm = vec3(1.0, 0.62, 0.28), red = vec3(1.0, 0.16, 0.08);
    float left = step(p.x, 300.0), right = step(1000.0, p.x), top = step(p.y, 420.0);
    vec3 c = warm * (left * bump(p.y, 640.0, 60.0) * 1.0 + left * bump(p.y, 1000.0, 36.0) * 0.25);
    c += warm * top * (0.55 * bump(p.x, 345.0, 40.0) + 0.6 * bump(p.x, 500.0, 34.0) + 0.75 * bump(p.x, 640.0, 60.0) + 0.5 * bump(p.x, 850.0, 24.0));
    c += red * (right * bump(p.y, 640.0, 60.0) * 0.8 + top * bump(p.x, 950.0, 44.0) * 0.35);
    return c;
}

float turned(float db) { return radians(-50.0 + (pow(10.0, db / 20.0) - 0.1) / (1.41253754 - 0.1) * 100.0); }

void main() {
    vec2 p = (qt_TexCoord0 * u.size - u.origin) / u.unit;
    float side = step(1288.0, p.x);
    vec2 q = p - vec2(side * ASIDE, 0.0);
    vec3 c;

    float outer = box(q, vec2(110.0, 349.0), vec2(1188.0, 1106.0), 40.0);
    float inner = box(q, vec2(139.0, 379.0), vec2(1160.0, 1076.0), 25.0);
    float hub = length(q - HUB);
    float dome = max(hub - 193.0, q.y - 1106.0);
    float collar = max(hub - 215.0, q.y - 1106.0);
    if (u.plated < 0.5) {
        c = panel(p);
        // The shadow under the glass, longest below it.
        float under = box(q, vec2(100.0, 372.0), vec2(1198.0, 1130.0), 60.0);
        c *= 1.0 - 0.80 * (1.0 - smoothstep(-30.0, 80.0, under)) * (0.10 + 0.90 * smoothstep(500.0, 1130.0, q.y));
        // The face, deep behind the glass.
        vec3 face = mix(vec3(0.070, 0.082, 0.100), vec3(0.050, 0.060, 0.074), smoothstep(380.0, 900.0, q.y));
        face += vec3(0.030, 0.034, 0.040) * smoothstep(600.0, 1000.0, q.y) * smoothstep(350.0, 1100.0, q.x) + vec3(0.016, 0.018, 0.022);
        float slant = q.x - mix(832.0, 1010.0, clamp((q.y - 379.0) / 360.0, 0.0, 2.0)) * 1.0;
        if (side > 0.5) slant = 340.0 - (q.x - 0.0) * 1.0 + mix(0.0, -70.0, clamp((q.y - 379.0) / 200.0, 0.0, 1.0)) ;
        float pane = smoothstep(-1.5, 1.5, slant) * (1.0 - smoothstep(380.0, 760.0, q.y));
        face += vec3(0.135, 0.158, 0.176) * pane * (side > 0.5 ? 0.75 : 0.35 + 0.65 * smoothstep(700.0, 1150.0, q.x));
        face *= 0.80 + 0.20 * (1.0 - smoothstep(-46.0, 0.0, inner));
        // The bevel between the two edges.
        vec3 bevel = c * 0.55 + vec3(0.062, 0.070, 0.082) * (0.7 + 0.6 * (1.0 - smoothstep(349.0, 1100.0, q.y))) + vec3(0.03) * bump(outer, -14.0, 9.0) + vec3(0.10, 0.12, 0.13) * (smoothstep(760.0, 1100.0, q.x) * bump(q.y, 363.0, 40.0) + smoothstep(1120.0, 1180.0, q.x) * (1.0 - smoothstep(380.0, 760.0, q.y)) * 0.6);
        vec3 glass = mix(bevel, face, ink(inner));
        // Its edges: bright lines, doubled where it is bent.
        float bright = shine(q);
        vec3 pale = vec3(0.74, 0.80, 0.86);
        vec3 warm = taken(q, side);
        glass += (pale * bright * 0.62 + warm * 0.9) * ink(abs(outer + 1.6) - 0.9);
        glass += pale * bright * 0.16 * ink(abs(outer + 7.0) - 0.8);
        glass += (pale * bright * 0.80 + warm * 0.95) * ink(abs(inner + 0.0) - 1.1);
        glass += (pale * bright * 0.34 + warm * 0.7) * ink(abs(inner + 5.0) - 0.8);
        glass += pale * bright * 0.24 * ink(abs(inner - 5.5) - 1.0);
        glass += pale * 0.07 * ink(abs(inner + 13.0) - 2.2) + pale * 0.05 * exp(-max(-inner, 0.0) / 9.0) * ink(inner);
        glass += warm * 0.16 * exp(-abs(inner + 2.0) / 9.0);
        // The bearing's cover, and the glass bent round it.
        vec3 ring = mix(bevel, face, 0.6) * (0.72 + 0.4 * (1.0 - smoothstep(880.0, 1100.0, q.y)));
        glass = mix(glass, ring, ink(collar));
        float up = (1.0 - smoothstep(880.0, 1106.0, q.y));
        glass += pale * (0.22 + 0.55 * up * up) * ink(abs(hub - 214.0) - 1.0) * step(q.y, 1106.0);
        vec3 metal = mix(vec3(0.090, 0.092, 0.108), vec3(0.066, 0.070, 0.086), smoothstep(897.0, 1106.0, q.y));
        glass = mix(glass, metal, ink(dome));
        glass += pale * (0.16 + 0.52 * up) * ink(abs(hub - 195.0) - 2.6) * step(q.y, 1106.0);
        c = mix(c, glass, ink(outer));
        // (The cover stands on the lower edge.)
        c = mix(c, vec3(0.0), ink(abs(q.y - 1107.0) - 1.6) * step(abs(q.x - 651.0), 193.0) * 0.8);
        // The mark's double bar.
        float mark = min(box(q, vec2(616.0, 971.0), vec2(686.0, 983.0), 3.0), box(q, vec2(616.0, 997.0), vec2(686.0, 1009.0), 3.0));
        c += vec3(0.95, 0.10, 0.05) * (0.42 * exp(-max(mark, 0.0) / 6.0) + 0.16 * exp(-max(mark, 0.0) / 24.0)) * (1.0 - ink(mark));
        c = mix(c, vec3(1.0, 0.353, 0.255), ink(mark));
    } else {
        c = pictured(p);
        // The glass takes light from the figures where it has an edge to catch it.
        float edge = max(0.0, dot(c, vec3(0.3, 0.5, 0.2)) - 0.085) * ink(outer) * (1.0 - smoothstep(6.0, 26.0, abs(inner - 4.0)));
        c += taken(q, side) * (edge * 2.6 + 0.10 * exp(-abs(inner) / 7.0));
    }

    // The scale, and under it the same in per cent of 0 VU. All of it is light behind the glass.
    vec2 v = q - PIVOT;
    float r = length(v), a = atan(v.x, -v.y), end = turned(3.0), zero = turned(0.0), first = turned(-20.0);
    float along = max(max(first - a, a - zero) * r, 0.0);              // how far beyond the amber part
    float amber = length(vec2(along, max(abs(r - 528.0) - 3.2, 0.0)));
    if (along <= 0.0) amber = abs(r - 528.0) - 3.2;
    float beyond = max(max(zero - a, a - end) * r, 0.0);
    float red = beyond > 0.0 ? length(vec2(beyond, max(abs(r - 524.0) - 7.2, 0.0))) : abs(r - 524.0) - 7.2;
    const float major[11] = float[11](-20.0, -10.0, -7.0, -5.0, -3.0, -2.0, -1.0, 0.0, 1.0, 2.0, 3.0);
    const float minor[10] = float[10](-15.0, -8.5, -6.0, -4.0, -2.5, -1.5, -0.5, 0.5, 1.5, 2.5);
    for (int i = 0; i < 21; ++i) {
        float db = i < 11 ? major[i] : minor[i - 11], from = db > 0.0 ? 518.0 : 525.0, to = i < 11 ? 562.0 : 545.0;
        float s = turned(db);
        vec2 e = vec2(abs((a - s) * r) - (i < 11 ? 2.9 : 1.9), max(from - r, r - to));
        float d = length(max(e, 0.0)) + min(max(e.x, e.y), 0.0);
        if (db > 0.0) red = min(red, d); else amber = min(amber, d);
    }
    float grey = 1e4, start = radians(-50.0);
    float back = max(max(start - a, a - zero) * r, 0.0);
    grey = back > 0.0 ? 1e4 : abs(r - 492.0) - 1.2;
    for (int part = 0; part <= 10; ++part) {
        float s = part == 0 ? start : radians(-50.0 + (float(part) / 10.0 - 0.1) / (1.41253754 - 0.1) * 100.0);
        if (part == 1) continue;                                       // (a tenth is where the scale begins)
        grey = min(grey, max(abs((a - s) * r) - 1.2, max((part % 2 == 0 ? 470.0 : 479.0) - r, r - 493.0)));
    }
    float shown = ink(outer);
    vec3 gold = vec3(1.0, 0.815, 0.545), fire = vec3(1.0, 0.300, 0.190);
    vec3 light = vec3(1.0, 0.52, 0.18) * (0.30 * exp(-max(amber, 0.0) / 5.0) + 0.085 * exp(-max(amber, 0.0) / 22.0));
    light += vec3(1.0, 0.13, 0.05) * (0.38 * exp(-max(red, 0.0) / 6.0) + 0.13 * exp(-max(red, 0.0) / 26.0));
    // (It lies on the face behind it, a little lower.)
    light += vec3(0.30, 0.14, 0.04) * 0.50 * bump(r, 512.0, 15.0) * (1.0 - smoothstep(-0.06, 0.03, max(first - a, a - zero)));
    light += vec3(0.04, 0.30, 0.34) * 0.42 * exp(-length(vec2((q.x - 651.0) / 1.7, q.y - 725.0)) / 34.0);        // (round the two letters)
    vec3 drawn = c + light * shown;
    drawn = mix(drawn, vec3(0.545, 0.555, 0.565), ink(grey) * 0.86);
    drawn = mix(drawn, gold, ink(amber));
    drawn = mix(drawn, fire * (1.0 + 0.10 * bump(r, 522.0, 5.0)), ink(red));
    // The pane's own reflections lie over the figures too.
    if (u.plated > 0.5) drawn += max(c - vec3(0.13, 0.14, 0.17), 0.0) * 0.6 * max(ink(amber), ink(red)) * shown;
    drawn += (grain(gl_FragCoord.xy) - 0.5) / 255.0;
    fragColor = vec4(drawn, 1.0) * u.qt_Opacity;
}
