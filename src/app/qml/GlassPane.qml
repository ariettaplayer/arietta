// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick

// A pane of dark glass with its shadow; or (`over`) the light of the room on it, to lie over what is behind the glass
// (shaders/pane.frag). As large as what it is in. Needs a graphics card.
Item {
    id: pane
    property real corner: 14
    property real over: 0
    ShaderEffect {
        readonly property size size: Qt.size(width, height)
        readonly property real margin: Math.round(pane.corner * 2.5)
        readonly property real corner: pane.corner
        readonly property real over: pane.over
        x: -margin
        y: -margin
        width: pane.width + 2 * margin
        height: pane.height + 2 * margin
        fragmentShader: "qrc:/arietta/shaders/pane.frag.qsb"
    }
}
