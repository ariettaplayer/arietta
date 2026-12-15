// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls.Basic
import "ViewKeys.js" as ViewKeys

// Albums as tiles: picture, title, artist, and what kind of audio it is.
// From the keyboard (ViewKeys.js): one stop for Tab, the arrows through the tiles, Enter opens
// the album, the menu key offers playing and queueing it; Tab goes on to "Play all" and the
// like above the tiles.
GridView {
    id: grid
    signal opened(var albumId)
    signal played(var albumId)
    signal queued(var albumId, bool next)
    // For the keys (ViewKeys.js).
    signal chosen(int index)
    signal menuAsked(int index, Item over)
    onChosen: index => { if (currentItem) grid.opened(currentItem.albumId) }
    onMenuAsked: (index, over) => {
        const id = over.albumId
        menu.offer([{ text: qsTr("Open"), act: () => grid.opened(id) },
                    { text: qsTr("Play"), act: () => grid.played(id) },
                    { text: qsTr("Play next"), act: () => grid.queued(id, true) },
                    { text: qsTr("Add to the queue"), act: () => grid.queued(id, false) },
                    { text: qsTr("Show the folder"), act: () => library.showFolder(id) }].concat((playback.setting("tools", []) || []).map(t => ({ text: qsTr("Open in %1").arg(t.name), act: () => library.runTool(t, 0, id) }))), over)
    }
    activeFocusOnTab: count > 0
    keyNavigationEnabled: true
    highlightMoveDuration: 0
    Accessible.role: Accessible.List
    Accessible.name: qsTr("Albums")
    onActiveFocusChanged: if (activeFocus && count > 0 && (currentIndex < 0 || currentIndex >= count)) currentIndex = 0
    Keys.onPressed: event => { if (ViewKeys.press(grid, event)) event.accepted = true }
    RowMenu { id: menu }
    // Above the tiles, where the page asks for it: all the albums shown, one after the other
    // (0), with their tracks at random (1), or the albums at random, each whole (2).
    property bool actions: false
    signal allPlayed(int how)
    header: Row {
        visible: grid.actions && grid.count > 1
        height: visible ? 50 : 0
        leftPadding: 8
        topPadding: 6
        spacing: 8
        TextButton { text: qsTr("Play all"); onClicked: grid.allPlayed(0) }
        TextButton { text: qsTr("Albums at random"); onClicked: grid.allPlayed(2) }
        TextButton { text: qsTr("Tracks at random"); onClicked: grid.allPlayed(1) }
    }

    readonly property int columns: Math.max(2, Math.floor(width / 196))
    cellWidth: Math.floor(width / columns)
    cellHeight: cellWidth + 62
    clip: true
    boundsBehavior: Flickable.StopAtBounds
    ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

    delegate: Item {
        id: tile
        required property var albumId
        required property string title
        required property string artist
        required property int year
        required property string format
        required property int channels
        required property string cover
        required property int index
        width: grid.cellWidth
        height: grid.cellHeight
        Accessible.role: Accessible.ListItem
        Accessible.name: [tile.title, tile.artist].concat(tile.year > 0 ? [tile.year] : []).concat(tile.format.length > 0 ? [tile.format] : []).join(", ")
        Accessible.focusable: true
        Accessible.selected: GridView.isCurrentItem
        Accessible.onPressAction: grid.opened(tile.albumId)

        Column {
            anchors.fill: parent
            anchors.margins: 8
            spacing: 6
            Cover {
                id: picture
                width: parent.width
                height: width
                source: tile.cover
                name: tile.title
                // The frame of the tile under the pointer, over the picture: a frame of the
                // square itself lies under the picture and showed only where there was none.
                Rectangle {
                    anchors.fill: parent
                    z: 3
                    color: "transparent"
                    border.color: Theme.signal
                    border.width: 2
                    visible: area.containsMouse || (tile.GridView.isCurrentItem && grid.activeFocus)
                }
                // What the audio is, in the corner: the one thing a listener who cares wants to see at once.
                Rectangle {
                    anchors.left: parent.left
                    anchors.bottom: parent.bottom
                    anchors.margins: 6
                    visible: tile.format.length > 0
                    color: "#C0131316"
                    width: kind.implicitWidth + 10
                    height: kind.implicitHeight + 4
                    Label2 {
                        Accessible.ignored: true
                        id: kind
                        anchors.centerIn: parent
                        text: tile.format + (tile.channels > 2 ? " · " + qsTr("%1 ch", "channels").arg(tile.channels) : "")
                        // On a dark band over the picture, light in both looks.
                        color: "#F2EEE4"
                        font.pixelSize: 10
                    }
                }
            }
            Text {
                textFormat: Text.PlainText
                Accessible.ignored: true
                width: parent.width
                text: tile.title
                color: Theme.paper
                font.pixelSize: Theme.normal
                elide: Text.ElideRight
            }
            Text {
                textFormat: Text.PlainText
                Accessible.ignored: true
                width: parent.width
                text: tile.artist + (tile.year > 0 ? "  ·  " + tile.year : "")
                color: Theme.dim
                font.pixelSize: Theme.small
                elide: Text.ElideRight
            }
        }
        // keys: the grid's (Enter, the menu key)
        MouseArea {
            id: area
            anchors.fill: parent
            hoverEnabled: true
            acceptedButtons: Qt.LeftButton | Qt.RightButton
            cursorShape: Qt.PointingHandCursor
            onClicked: mouse => {
                grid.currentIndex = tile.index
                if (mouse.button === Qt.RightButton) grid.menuAsked(tile.index, tile)
                else grid.opened(tile.albumId)
            }
            onDoubleClicked: mouse => { if (mouse.button === Qt.LeftButton) grid.played(tile.albumId) }
        }
    }
}
