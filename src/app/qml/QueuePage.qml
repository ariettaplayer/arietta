// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls.Basic

// The queue in the order it plays. From the keyboard: Enter plays an entry, Alt+Up and Alt+Down
// move it, Delete takes it out (all those chosen, where it is one of them), the menu key offers
// the same. Several are chosen as KeyedList.qml says: to play next, or out of the queue.
Item {
    readonly property string heading: qsTr("Queue")

    Label2 {
        anchors.centerIn: parent
        visible: playback.queue.count === 0
        text: qsTr("The queue is empty")
        font.pixelSize: Theme.large
        font.weight: Font.Light
    }
    Row {
        anchors.right: parent.right
        anchors.top: parent.top
        anchors.margins: 12
        spacing: 8
        visible: playback.queue.count > 0
        TextButton { text: qsTr("Keep as a playlist"); onClicked: ApplicationWindow.window.choosePlaylist([], 0, true) }
        TextButton { text: qsTr("Clear"); onClicked: playback.clearQueue() }
    }
    KeyedList {
        id: list
        anchors.fill: parent
        anchors.margins: 12
        anchors.topMargin: 54
        model: playback.queue
        name: qsTr("Queue")
        keyRole: "entryId"
        manyDeeds: () => [{ text: qsTr("Move to play next"), act: () => playback.moveEntriesNext(list.chosenValues("entryId")) },
                          { text: qsTr("Take out of the queue"), act: () => list.removeChosen() }]
        function removeChosen() {
            playback.removeEntries(chosenValues("entryId"))
            chooseNone()
        }
        // An entry moved by the keys stays the current one.
        function move(index, by) {
            if (index + by < 0 || index + by >= count) return
            playback.moveEntry(itemAtIndex(index).entryId, index + by)
            Qt.callLater(() => list.currentIndex = index + by)
        }
        function remove(index) {
            playback.removeEntry(itemAtIndex(index).entryId)
            Qt.callLater(() => list.currentIndex = Math.min(index, list.count - 1))
        }
        onChosen: index => playback.playEntry(currentItem.entryId)
        onMenuAsked: (index, over) => offer([{ text: qsTr("Play"), act: () => playback.playEntry(over.entryId) },
                                             { text: qsTr("Move up"), act: () => list.move(index, -1) },
                                             { text: qsTr("Move down"), act: () => list.move(index, 1) },
                                             { text: qsTr("Take out of the queue"), act: () => list.remove(index) }], over)
        onOtherKey: event => {
            if (!currentItem) return
            if (event.key === Qt.Key_Delete && event.modifiers === Qt.NoModifier) {
                if (many && isChosenAt(currentIndex)) list.removeChosen()
                else list.remove(currentIndex)
            }
            else if (event.key === Qt.Key_Up && event.modifiers === Qt.AltModifier) list.move(currentIndex, -1)
            else if (event.key === Qt.Key_Down && event.modifiers === Qt.AltModifier) list.move(currentIndex, 1)
            else return
            event.accepted = true
        }
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }
        delegate: Rectangle {
            id: row
            required property int index
            required property var entryId
            required property string title
            required property string artist
            required property string album
            required property double seconds
            required property bool current
            readonly property bool picked: list.isChosen(row.entryId)
            width: list.width
            height: 40
            color: row.picked ? Theme.chosen : over.hovered ? Theme.raised : "transparent"
            Accessible.role: Accessible.ListItem
            Accessible.name: [row.title].concat([row.artist, row.album].filter(s => s.length > 0)).concat([library.timeText(row.seconds)])
                             .concat(row.current ? [qsTr("playing")] : []).join(", ")
            Accessible.focusable: true
            Accessible.selectable: true
            Accessible.selected: row.picked
            Accessible.onPressAction: playback.playEntry(row.entryId)
            Ring { shown: row.ListView.isCurrentItem && list.keysHere }
            Rectangle { visible: row.current; width: 3; height: parent.height; color: Theme.signal }
            Label2 {
                id: place
                x: 12
                width: 30
                anchors.verticalCenter: parent.verticalCenter
                text: row.index + 1
                horizontalAlignment: Text.AlignRight
                font.pixelSize: Theme.normal
                color: row.current ? Theme.signal : Theme.dim
            }
            Text {
                anchors.left: place.right
                anchors.leftMargin: 16
                anchors.right: tail.left
                anchors.rightMargin: 16
                anchors.verticalCenter: parent.verticalCenter
                textFormat: Text.StyledText
                elide: Text.ElideRight
                color: row.current ? Theme.signal : Theme.paper
                font.pixelSize: Theme.normal
                text: {
                    const clean = s => s.replace(/&/g, "&amp;").replace(/</g, "&lt;")
                    const other = [row.artist, row.album].filter(s => s.length > 0).map(clean).join("  ·  ")
                    return clean(row.title) + (other.length > 0 ? "  <font color=\"" + Theme.dim + "\">" + other + "</font>" : "")
                }
            }
            Row {
                id: tail
                anchors.right: parent.right
                anchors.rightMargin: 16
                anchors.verticalCenter: parent.verticalCenter
                spacing: 16
                Repeater {
                    model: [{ word: qsTr("up"), by: -1 }, { word: qsTr("down"), by: 1 }, { word: qsTr("remove"), by: 0 }]
                    Label2 {
                        required property var modelData
                        visible: over.hovered
                        text: modelData.word
                        caps: true
                        color: wordArea.containsMouse ? Theme.signal : Theme.dim
                        // keys: Alt+Up, Alt+Down, Delete, and the row's menu
                        MouseArea {
                            id: wordArea
                            anchors.fill: parent
                            anchors.margins: -6
                            hoverEnabled: true
                            onClicked: modelData.by === 0 ? playback.removeEntry(row.entryId) : playback.moveEntry(row.entryId, row.index + modelData.by)
                        }
                    }
                }
                Label2 {
                    text: library.timeText(row.seconds)
                    width: 44
                    horizontalAlignment: Text.AlignRight
                    font.pixelSize: Theme.normal
                }
            }
            // keys: Enter, the list's; Shift and Ctrl with the arrows and Space choose
            MouseArea { anchors.fill: parent; anchors.rightMargin: 260; onClicked: mouse => list.clickedAt(row.index, mouse.modifiers); onDoubleClicked: playback.playEntry(row.entryId) }
            HoverHandler { id: over }
            TapHandler { acceptedButtons: Qt.RightButton; onTapped: list.rightClickedAt(row.index, row) }
        }
    }
}
