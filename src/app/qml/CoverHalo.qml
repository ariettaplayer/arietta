// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick

// The cover's light on the room behind it (shaders/halo.frag), laid behind the cover and as large. Needs a graphics card.
Item {
    id: halo
    property url source
    property real bright: 1
    Image {
        id: small
        visible: false                      // (only what the shader draws from)
        source: halo.source
        sourceSize: Qt.size(160, 160)
        width: 160; height: 160
        asynchronous: true
        mipmap: true
    }
    ShaderEffect {
        readonly property var cover: small
        readonly property size size: Qt.size(width, height)
        readonly property real margin: Math.round(halo.width * 0.42)
        readonly property real bright: halo.bright
        x: -margin
        y: -margin
        width: halo.width + 2 * margin
        height: halo.height + 2 * margin
        opacity: small.status === Image.Ready ? 1 : 0
        Behavior on opacity { NumberAnimation { duration: 600 } }
        fragmentShader: "qrc:/arietta/shaders/halo.frag.qsb"
    }
}
