// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick

// The tube of a channel's level (shaders/level.frag), laid over the place of its scale: as wide as from the scale's beginning to full
// scale, with the room round it that its light takes. Needs a graphics card.
ShaderEffect {
    id: tube
    required property real wide             // of the scale
    required property real high             // of the tube
    property real lit: 0                    // pixels from the scale's beginning: the RMS, the peak, and the highest of late (-1: none)
    property real peak: 0
    property real hold: -1
    property color glow: "#FDEDD6"          // of the light, and of the glass it stands in
    property color tinge: "#FFE0C8"
    readonly property real room: high * 1.4
    readonly property size size: Qt.size(width, height)
    readonly property vector4d place: Qt.vector4d(room, room + wide, height / 2, high / 2)
    x: -room
    y: (high - height) / 2
    width: wide + 2 * room
    height: high + 2 * room
    fragmentShader: "qrc:/arietta/shaders/level.frag.qsb"
}
