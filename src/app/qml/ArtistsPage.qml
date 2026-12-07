// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls.Basic

Item {
    signal artistOpened(var personId)
    readonly property string heading: qsTr("Artists")

    KeyedList {
        id: list
        anchors.fill: parent
        anchors.margins: 12
        model: library.artists
        name: qsTr("Artists")
        onChosen: index => artistOpened(currentItem.personId)
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }
        delegate: Rectangle {
            id: row
            required property var personId
            required property string name
            required property int albums
            required property int tracks
            required property int index
            width: list.width
            height: 42
            color: area.containsMouse ? Theme.raised : "transparent"
            Accessible.role: Accessible.ListItem
            Accessible.name: row.name + ", " + info.text
            Accessible.focusable: true
            Accessible.selected: ListView.isCurrentItem
            Accessible.onPressAction: artistOpened(row.personId)
            Ring { shown: row.ListView.isCurrentItem && list.keysHere }
            Text {
                textFormat: Text.PlainText
                x: 14
                anchors.verticalCenter: parent.verticalCenter
                width: parent.width - 220
                text: row.name
                color: Theme.paper
                font.pixelSize: Theme.normal + 1
                elide: Text.ElideRight
            }
            Label2 {
                id: info
                anchors.right: parent.right
                anchors.rightMargin: 18
                anchors.verticalCenter: parent.verticalCenter
                text: qsTr("%n album(s)", "", row.albums) + "  ·  " + qsTr("%n track(s)", "", row.tracks)
            }
            // keys: Enter, the list's
            MouseArea { id: area; anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor; onClicked: { list.clickedAt(row.index); artistOpened(row.personId) } }
        }
    }
}
