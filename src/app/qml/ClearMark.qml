// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick

// The "×" at the end of a search or filter field while something is typed in it: a click empties
// the field and leaves the keys in it. Not a stop of its own for Tab: Escape empties the field.
Item {
    id: mark
    signal cleared()
    implicitWidth: 22
    implicitHeight: 22
    Sign {
        anchors.centerIn: parent
        width: 14
        height: 14
        shape: "clear"
        color: press.containsMouse ? Theme.paper : Theme.dim
    }
    Press {
        id: press
        keyed: false
        name: qsTr("Clear")
        tip: qsTr("Clear (Escape)")
        onActivated: mark.cleared()
    }
}
