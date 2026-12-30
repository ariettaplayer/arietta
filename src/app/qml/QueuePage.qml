// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls.Basic

// The queue in the order it plays. From the keyboard: Enter plays an entry, Alt+Up and Alt+Down
// move it, Delete takes it out (all those chosen, where it is one of them), the menu key offers
// the same. Several are chosen as KeyedList.qml says: to play next, or out of the queue. With the
// pointer an entry is dragged by its grip (in place of its number under the pointer) to where it
// is to play.
BrowsePage {
    navigationViews: [list]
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
        anchors.topMargin: 12
        anchors.rightMargin: Theme.edge
        spacing: 8
        visible: playback.queue.count > 0
        TextButton { text: qsTr("Keep as a playlist"); onClicked: ApplicationWindow.window.choosePlaylist([], 0, true) }
        SureButton {
            // A long queue (a whole library, an evening put together) is asked about first.
            text: sure ? qsTr("Really clear it?") : qsTr("Clear")
            asks: playback.queue.count > 20
            onConfirmed: playback.clearQueue()
        }
    }
    KeyedList {
        id: list
        anchors.fill: parent
        anchors.margins: Theme.edge - 12
        anchors.topMargin: 58
        model: playback.queue
        name: qsTr("Queue")
        keyRole: "entryId"
        manyDeeds: () => [{ text: qsTr("Move to play next"), act: () => playback.moveEntriesNext(list.chosenValues("entryId")) },
                          { text: qsTr("Take out of the queue"), act: () => list.removeChosen() }]
        function removeChosen() {
            playback.removeEntries(chosenValues("entryId"))
            chooseNone()
        }
        // Dragging an entry by its grip: where it would go is a line between two rows, the list
        // scrolls by itself near its ends, and it is moved where it is let go.
        readonly property int rowHeight: 40
        property int dragFrom: -1              // the row being dragged; -1: none
        property var dragEntry: 0
        property int dropAt: -1                // the gap it would go to: before that row (count: at the end)
        property real dragY: 0                 // the pointer, in the list's own place
        function dragTo(y) {
            dragY = y
            dropAt = Math.max(0, Math.min(count, Math.round((y + contentY - originY) / rowHeight)))
        }
        function dropped() {
            const from = dragFrom, to = dropAt
            dragFrom = -1
            dropAt = -1
            if (from < 0 || to < 0 || to === from || to === from + 1) return
            playback.moveEntry(dragEntry, to > from ? to - 1 : to)
            Qt.callLater(() => list.currentIndex = to > from ? to - 1 : to)
        }
        Timer {
            interval: 30
            repeat: true
            running: list.dragFrom >= 0 && (list.dragY < 30 || list.dragY > list.height - 30)
            onTriggered: {
                const by = list.dragY < 30 ? -12 : 12
                list.contentY = Math.max(list.originY, Math.min(list.originY + list.contentHeight - list.height, list.contentY + by))
                list.dragTo(list.dragY)
            }
        }
        Rectangle {
            visible: list.dragFrom >= 0 && list.dropAt >= 0
            z: 5
            x: 0
            y: list.originY + list.dropAt * list.rowHeight - 1
            width: list.width
            height: 2
            color: Theme.signal
        }
        // An entry moved by the keys stays the current one.
        // (By the entry, not its place: the queue may change while a menu stands open.)
        function move(entry, by) {
            const index = playback.queue.values("entryId").indexOf(entry)
            if (index < 0 || index + by < 0 || index + by >= count) return
            playback.moveEntry(entry, index + by)
            Qt.callLater(() => list.currentIndex = index + by)
        }
        function remove(entry) {
            const index = playback.queue.values("entryId").indexOf(entry)
            if (index < 0) return
            playback.removeEntry(entry)
            Qt.callLater(() => list.currentIndex = Math.min(index, list.count - 1))
        }
        onChosen: index => playback.playEntry(currentItem.entryId)
        onMenuAsked: (index, over) => {
            const album = over.trackId ? library.albumOfTrack(over.trackId) : 0
            const person = ApplicationWindow.window.artistId(over.artist)
            const entry = over.entryId
            const actions = [{ text: qsTr("Play"), act: () => playback.playEntry(entry) },
                             { text: qsTr("Move up"), act: () => list.move(entry, -1) },
                             { text: qsTr("Move down"), act: () => list.move(entry, 1) },
                             { text: qsTr("Take out of the queue"), act: () => list.remove(entry) }]
            if (album) actions.push({ text: qsTr("Open the album"), act: () => ApplicationWindow.window.openAlbum(album) })
            if (person) actions.push({ text: qsTr("Open the artist"), act: () => ApplicationWindow.window.openArtist(person) })
            offer(actions.concat(ApplicationWindow.window.noteDeeds(over.trackId, over.title), ApplicationWindow.window.trackLinks(over.trackId, false)), over)
        }
        onOtherKey: event => {
            if (!currentItem) return
            if (event.key === Qt.Key_Delete && event.modifiers === Qt.NoModifier) {
                if (many && isChosenAt(currentIndex)) list.removeChosen()
                else list.remove(currentItem.entryId)
            }
            else if (event.key === Qt.Key_Up && event.modifiers === Qt.AltModifier) list.move(currentItem.entryId, -1)
            else if (event.key === Qt.Key_Down && event.modifiers === Qt.AltModifier) list.move(currentItem.entryId, 1)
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
            required property var trackId
            readonly property bool picked: list.isChosen(row.entryId)
            width: list.width
            height: list.rowHeight
            opacity: list.dragFrom === row.index ? 0.5 : 1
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
                visible: !(over.hovered || grip.pressed)
                text: row.index + 1
                horizontalAlignment: Text.AlignRight
                font.pixelSize: Theme.normal
                color: row.current ? Theme.signal : Theme.dim
            }
            // The grip, where the number is, under the pointer: two columns of three dots.
            Grid {
                anchors.right: place.right
                anchors.rightMargin: 2
                anchors.verticalCenter: parent.verticalCenter
                visible: !place.visible
                columns: 2
                spacing: 3
                Repeater {
                    model: 6
                    Rectangle { width: 3; height: 3; color: grip.containsMouse || grip.pressed ? Theme.paper : Theme.dim }
                }
            }
            // The album's picture, where the entry is a track of the library.
            Cover {
                id: picture
                anchors.left: place.right
                anchors.leftMargin: 14
                anchors.verticalCenter: parent.verticalCenter
                width: 30
                height: 30
                source: row.trackId > 0 ? library.coverOfTrack(row.trackId) : ""
                name: row.album.length > 0 ? row.album : row.title
            }
            Text {
                anchors.left: picture.right
                anchors.leftMargin: 14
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
            // keys: Alt+Up and Alt+Down move the entry, and the row's menu
            MouseArea {
                id: grip
                readonly property bool queueGrip: true
                x: 0
                width: place.x + place.width + 4
                height: parent.height
                hoverEnabled: true
                preventStealing: true
                cursorShape: pressed ? Qt.ClosedHandCursor : Qt.OpenHandCursor
                onPressed: mouse => {
                    list.dragEntry = row.entryId
                    list.dragFrom = row.index
                    list.dragTo(mapToItem(list, mouse.x, mouse.y).y)
                }
                onPositionChanged: mouse => { if (pressed) list.dragTo(mapToItem(list, mouse.x, mouse.y).y) }
                onReleased: list.dropped()
                onCanceled: {
                    list.dragFrom = -1
                    list.dropAt = -1
                }
            }
            HoverHandler { id: over }
            TapHandler { acceptedButtons: Qt.RightButton; onTapped: list.rightClickedAt(row.index, row) }
        }
    }
}
