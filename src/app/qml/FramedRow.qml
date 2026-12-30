// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Layouts

// One of the things in a frame (Framed.qml): what is in it stands one under another. `lit`: the one
// in use, on a lighter ground with a bar in the signal's colour at its edge.
Rectangle {
    id: row
    default property alias parts: inside.data
    property alias spacing: inside.spacing
    property bool lit: false
    Layout.fillWidth: true
    implicitHeight: inside.implicitHeight + 20
    color: lit ? Theme.panel : Theme.night
    ColumnLayout {
        id: inside
        x: 14
        y: 10
        width: row.width - 28
        spacing: 6
    }
    Rectangle { visible: row.lit; width: 4; height: parent.height; color: Theme.signal }
}
