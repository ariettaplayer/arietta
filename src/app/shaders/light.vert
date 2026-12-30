#version 440
// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// The whole of a picture made of light.
layout(location = 0) out vec2 at;          // 0, 0 at the top left
layout(std140, binding = 0) uniform U { vec4 size; vec4 what; vec4 more[12]; } u;
void main() { vec2 p = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2); at = vec2(p.x, u.size.w > 0.5 ? 1.0 - p.y : p.y); gl_Position = vec4(p * 2.0 - 1.0, 1.0, 1.0); }
