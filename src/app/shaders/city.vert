#version 440
// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
layout(location = 0) out vec2 at;          // 0, 0 at the top left
layout(std140, binding = 0) uniform U { vec4 size; vec4 level; vec4 sides; vec4 more; vec4 rise; vec4 quick; vec4 left[15]; vec4 right[15]; vec4 trail[30]; vec4 last[10]; vec4 stage[60]; vec4 width[30]; vec4 plot; vec4 keys[12]; } u;
void main() { vec2 p = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2); at = vec2(p.x, u.size.w > 0.5 ? 1.0 - p.y : p.y); gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0); }
