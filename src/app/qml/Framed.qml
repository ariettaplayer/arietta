// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Layouts

// The things of one kind on a page of settings (folders, servers, presets), one under another in
// a frame, with a line between them: rows of FramedRow, as a rule out of a Repeater. The frame and
// the lines are what shows of it between the rows. `shown`: false while there is none.
Rectangle {
    id: framed
    default property alias rows: inside.data
    property bool shown: true
    visible: shown
    Layout.fillWidth: true
    Layout.maximumWidth: 1060
    implicitHeight: inside.implicitHeight + 2
    color: Theme.line
    ColumnLayout {
        id: inside
        x: 1
        y: 1
        width: framed.width - 2
        spacing: 1
    }
}
