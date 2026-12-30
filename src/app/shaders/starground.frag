#version 440
// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// Behind the constellation: a blue night, and the chart the notes lie on: its rim with a mark for each tenth of a semitone's way
// round, a longer one and a line inwards for each of the twelve notes, and a faint circle for each octave.
layout(location = 0) in vec2 at;
layout(location = 0) out vec4 color;
layout(std140, binding = 0) uniform U { vec4 size; vec4 what; vec4 more[12]; } u;
const float turn = 6.28318531;
// A line so many pixels wide, that far away.
float line(float off, float wide) { return clamp(wide * 0.5 + 0.5 - abs(off), 0.0, 1.0); }
void main() {
    float tall = u.more[0].x, fine = max(tall / 1440.0, 0.55);
    vec2 p = (at - 0.5) * u.size.xy;
    float r = length(p), way = atan(p.x, -p.y) / turn;               // (0 at the top, on with the clock)
    vec2 above = (at - vec2(0.5, 0.02)) / vec2(0.42, 0.42), side = (at - vec2(0.5)) / vec2(0.62, 0.70);
    vec3 c = vec3(0.0003, 0.0006, 0.0011) + vec3(0.0006, 0.0021, 0.0052) * exp(-dot(above, above)) + vec3(0.0002, 0.0007, 0.0015) * exp(-dot(side, side));
    c *= 1.0 - 0.55 * exp(-r * r / (0.05 * tall * tall));
    vec3 steel = vec3(0.150, 0.200, 0.260);
    c += steel * (0.85 * line(r - 0.448 * tall, 2.2 * fine) + 0.22 * line(r - 0.424 * tall, 1.2 * fine));
    // (A C lies where the notes' angle is a whole turn.)
    for (int o = 0; o < 6; ++o) {
        float ring = tall * (0.075 + 0.335 * (12.0 * float(o) + 36.0 - u.more[0].z) / (u.more[0].y - 1.0));
        c += steel * 0.055 * line(r - ring, 1.0);
    }
    float tick = way * 120.0, note = way * 12.0;
    float off = (tick - round(tick)) / 120.0 * turn * r, spoke = (note - round(note)) / 12.0 * turn * r;
    bool of_note = abs(note - round(note)) < 0.04;
    float inner = (of_note ? 0.4325 : 0.4425) * tall;
    if (r < 0.448 * tall && r > inner) c += steel * (of_note ? 0.95 : 0.40) * line(of_note ? spoke : off, of_note ? 2.2 * fine : 1.2 * fine);
    if (r > 0.050 * tall && r < 0.424 * tall) c += mix(vec3(0.060, 0.034, 0.016), vec3(0.020, 0.034, 0.055), smoothstep(0.10, 0.28, r / tall)) * 0.55 * line(spoke, 1.0);
    color = vec4(c, 1.0);
}
