#version 440
// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
layout(location = 0) out vec2 uv;
layout(std140, binding = 0) uniform U { vec4 texel; vec4 flip; } u;
void main() { vec2 p = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2); uv = p; if (u.flip.x > 0.5) uv.y = 1.0 - uv.y; gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0); }
