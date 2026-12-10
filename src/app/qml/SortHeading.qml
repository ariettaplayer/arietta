// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick

// The heading of a column of a list. A click sorts by it (again: the other way round); a
// heading without a key sorts nothing. `offersMenu`: a right click, the menu key and Shift+F10
// ask for `menuAsked` (the columns there can be).
Item {
    id: heading
    property string text
    property string key
    property string sortedBy
    property bool down: false
    property bool atEnd: false         // for numbers: the heading stands where they end
    property bool offersMenu: false
    signal asked(string key)
    signal menuAsked()
    readonly property bool sorted: key !== "" && key === sortedBy
    implicitHeight: 30
    clip: true

    Label2 {
        Accessible.ignored: true
        id: word
        x: heading.atEnd ? heading.width - implicitWidth - (heading.sorted ? 14 : 0) : 0
        anchors.verticalCenter: parent.verticalCenter
        width: Math.min(implicitWidth, heading.width - (heading.sorted ? 14 : 0))
        text: heading.text
        caps: true
        color: heading.sorted ? Theme.signal : area.containsMouse ? Theme.paper : Theme.dim
    }
    Chevron {
        visible: heading.sorted
        anchors.left: word.right
        anchors.leftMargin: 5
        anchors.verticalCenter: parent.verticalCenter
        up: !heading.down
        color: Theme.signal
    }
    Press {
        id: area
        enabled: heading.key !== ""
        role: Accessible.ColumnHeader
        name: heading.text
        description: heading.sorted ? (heading.down ? qsTr("sorted, highest first") : qsTr("sorted, lowest first")) : qsTr("sorts by this")
        offersMenu: heading.offersMenu
        onActivated: heading.asked(heading.key)
        onMenuAsked: heading.menuAsked()
    }
}
