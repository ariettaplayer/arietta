// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick

// The mark of the one in use in a list of settings: two words on the signal's colour, as an action
// that matters is written (TextButton). A screen reader is told by the row itself.
Rectangle {
    implicitWidth: word.implicitWidth + 16
    implicitHeight: word.implicitHeight + 6
    color: Theme.signal
    Label2 {
        id: word
        Accessible.ignored: true
        anchors.centerIn: parent
        text: qsTr("In use")
        caps: true
        color: Theme.light ? "#FFFFFF" : Theme.night
        font.bold: true
    }
}
