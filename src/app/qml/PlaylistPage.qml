// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Dialogs

// One playlist: its name, what can be done with it, and its entries in order.
BrowsePage {
    id: page
    navigationViews: [entries]
    readonly property var list: library.playlist
    readonly property string heading: list.name ?? ""
    signal removed()
    signal ruleAsked(var playlistId, string name, string rule)       // the rule of one that keeps itself is to be changed
    readonly property bool smart: list.smart ?? false
    readonly property bool found: list.found ?? false        // a playlist file in a music folder: it is as the file says
    readonly property bool byHand: !smart && !found
    // Files and folders dropped on the window while this page is shown go into the playlist
    // (the window asks: see Main.qml), unless a rule or a file decides what it holds.
    readonly property bool takesDrops: byHand && list.playlistId !== undefined
    function dropped(urls) { playback.addToPlaylist(list.playlistId, urls) }

    FileDialog {
        id: adder
        title: qsTr("Music for this playlist")
        fileMode: FileDialog.OpenFiles
        onAccepted: playback.addToPlaylist(page.list.playlistId, selectedFiles)
    }
    FolderDialog {
        id: folderAdder
        title: qsTr("A folder of music for this playlist")
        onAccepted: playback.addToPlaylist(page.list.playlistId, [selectedFolder])
    }

    FileDialog {
        id: exporter
        title: qsTr("Write the playlist as a file")
        fileMode: FileDialog.SaveFile
        // The kind chosen below the name, where the name gives none.
        defaultSuffix: (selectedNameFilter.extensions ?? []).length > 0 ? selectedNameFilter.extensions[0] : "m3u8"
        nameFilters: [qsTr("Playlists (*.m3u8 *.m3u)"), qsTr("XSPF playlists (*.xspf)"), qsTr("PLS playlists (*.pls)")]
        onAccepted: library.exportPlaylist(page.list.playlistId, selectedFile)
    }

    // What can be done with it; in a narrow window the row goes on in a second one.
    Flow {
        id: tools
        x: Theme.edge
        y: 16
        width: page.width - 2 * Theme.edge - counter.width - 28
        spacing: 8
        TextButton { text: qsTr("Play"); strong: true; enabledNow: (page.list.entries ?? 0) > 0; onClicked: playback.playPlaylist(page.list.playlistId, 0) }
        TextButton { text: qsTr("Next"); enabledNow: (page.list.entries ?? 0) > 0; onClicked: { playback.queuePlaylist(page.list.playlistId, true); said(qsTr("is next")) } }
        TextButton { text: qsTr("Queue"); enabledNow: (page.list.entries ?? 0) > 0; onClicked: { playback.queuePlaylist(page.list.playlistId, false); said(qsTr("added")) } }
        TextButton { visible: page.byHand; text: qsTr("Add files"); onClicked: adder.open() }
        TextButton { visible: page.byHand; text: qsTr("Add a folder"); onClicked: folderAdder.open() }
        TextButton {
            visible: page.found
            text: qsTr("Make a copy of your own")
            onClicked: {
                const made = library.copyPlaylist(page.list.playlistId)
                if (made) library.openPlaylist(made)
            }
        }
        TextButton { visible: page.found; text: qsTr("Show the file"); onClicked: library.showPlaylistFile(page.list.playlistId) }
        Field {
            id: name
            visible: !page.found
            least: 220
            hint: qsTr("Another name")
            onAccepted: {
                taken = text.trim().length > 0 && !library.renamePlaylist(page.list.playlistId, text)
                if (!taken) text = ""
            }
            onTextChanged: taken = false
            property bool taken: false
        }
        Label2 {
            objectName: "nameTaken"
            visible: name.taken
            height: name.height
            verticalAlignment: Text.AlignVCenter
            text: qsTr("Another playlist has that name")
            color: Theme.signal
        }
        TextButton { text: qsTr("Write as a file"); enabledNow: (page.list.entries ?? 0) > 0; onClicked: exporter.open() }
        TextButton { text: qsTr("Write as other files"); enabledNow: (page.list.entries ?? 0) > 0; onClicked: ApplicationWindow.window.openConvert({ playlistId: page.list.playlistId }) }
        SureButton {
            visible: !page.found
            text: sure ? qsTr("Really remove it?") : qsTr("Remove")
            what: page.list.playlistId
            onConfirmed: {
                library.removePlaylist(page.list.playlistId)
                page.removed()
            }
        }
    }
    Label2 {
        id: counter
        anchors.right: parent.right
        anchors.rightMargin: 28
        y: tools.y + 10
        text: page.list.entries === undefined ? "" : qsTr("%n track(s)", "", page.list.entries) + "  ·  " + page.list.duration
    }
    // One that keeps itself: its rule, and the way to another one.
    Row {
        id: ruleLine
        visible: page.smart
        x: Theme.edge
        y: tools.y + tools.height + 12
        spacing: 12
        Label2 { anchors.verticalCenter: parent.verticalCenter; text: qsTr("Keeps itself by") }
        Text {
            textFormat: Text.PlainText
            anchors.verticalCenter: parent.verticalCenter
            width: Math.min(implicitWidth, page.width - 420)
            text: (page.list.rule ?? "").length > 0 ? page.list.rule : qsTr("everything")
            color: Theme.paper
            font.pixelSize: Theme.normal
            elide: Text.ElideRight
        }
        TextButton { text: qsTr("Change the rule"); onClicked: page.ruleAsked(page.list.playlistId, page.list.name, page.list.rule ?? "") }
    }
    // One found in a music folder: where its file is, and what follows from that.
    Label2 {
        id: foundLine
        visible: page.found
        x: Theme.edge
        y: tools.y + tools.height + 12
        width: page.width - 2 * Theme.edge
        wrapMode: Text.Wrap
        text: qsTr("A playlist file in a music folder: %1. It holds what the file says, and changes when the file does; to change it here, make a copy of your own.").arg(page.list.file ?? "")
    }
    Label2 {
        anchors.centerIn: parent
        width: parent.width - 80
        horizontalAlignment: Text.AlignHCenter
        wrapMode: Text.Wrap
        visible: library.playlistEntries.count === 0
        text: !page.smart ? qsTr("Nothing in it yet") : (page.list.problem ?? "").length > 0 ? qsTr("Its rule cannot be read: %1").arg(page.list.problem) : qsTr("Its rule finds nothing at the moment")
        font.pixelSize: Theme.large
        font.weight: Font.Light
    }
    // How music gets into it, said where somebody stands who wonders.
    Label2 {
        anchors.horizontalCenter: parent.horizontalCenter
        anchors.verticalCenter: parent.verticalCenter
        anchors.verticalCenterOffset: 64
        width: Math.min(parent.width - 80, 640)
        horizontalAlignment: Text.AlignHCenter
        wrapMode: Text.Wrap
        visible: page.byHand && library.playlistEntries.count === 0
        text: qsTr("\"Add files\" and \"Add a folder\" above take music from anywhere, and so does dropping files on this page. From the library: the words \"+ playlist\" at the end of a track's line (they appear under the pointer, and are in the track's menu: the menu key), \"Into a playlist\" on an album's page, and \"Keep as a playlist\" on the queue's.")
    }
    KeyedList {
        id: entries
        anchors.fill: parent
        anchors.margins: Theme.edge - 12
        anchors.topMargin: page.smart ? ruleLine.y + ruleLine.height + 12 : page.found ? foundLine.y + foundLine.height + 12 : tools.y + tools.height + 16
        model: library.playlistEntries
        name: page.list.name ?? ""
        // Several chosen: what can be done with the tracks of the library among them, and out of
        // the playlist (one the listener changes by hand; a rule or a file decides what the others hold).
        keyRole: "entryId"
        manyDeeds: () => entries.trackDeeds(() => entries.chosenValues("trackId").filter(id => id > 0))
                         .concat([{ text: qsTr("Take out of the playlist"), enabled: page.byHand, act: () => entries.removeChosen() }])
        function removeChosen() {
            if (!page.byHand) return
            library.removeFromPlaylistAt(page.list.playlistId, chosenRows())
            chooseNone()
        }
        function move(index, by) {
            if (!page.byHand || index + by < 0 || index + by >= count) return
            library.moveInPlaylist(page.list.playlistId, index, index + by)
            Qt.callLater(() => entries.currentIndex = index + by)
        }
        function remove(index) {
            if (!page.byHand) return
            library.removeFromPlaylist(page.list.playlistId, index)
            Qt.callLater(() => entries.currentIndex = Math.min(index, entries.count - 1))
        }
        onChosen: index => { if (!currentItem.missing) playback.playPlaylist(page.list.playlistId, index, currentItem.entryId) }
        onMenuAsked: (index, over) => {
            // (By the entry, not its place: the playlist may change while the menu stands open.)
            const entry = over.entryId, now = act => { const at = library.playlistEntries.values("entryId").indexOf(entry); if (at >= 0) act(at) }
            const play = over.missing ? [] : [{ text: qsTr("Play from here"), act: () => playback.playPlaylist(page.list.playlistId, index, entry) }]
            const actions = !page.byHand ? play : play.concat([{ text: qsTr("Move up"), act: () => now(at => entries.move(at, -1)) },
                                                   { text: qsTr("Move down"), act: () => now(at => entries.move(at, 1)) },
                                                   { text: qsTr("Take out of the playlist"), act: () => now(at => entries.remove(at)) }])
            offer(actions.concat(over.missing ? [] : ApplicationWindow.window.noteDeeds(over.trackId, over.title), over.missing ? [] : ApplicationWindow.window.trackLinks(over.trackId, true)), over)
        }
        onOtherKey: event => {
            if (!currentItem) return
            if (event.key === Qt.Key_Delete && event.modifiers === Qt.NoModifier) {
                if (many && isChosenAt(currentIndex)) entries.removeChosen()
                else entries.remove(currentIndex)
            }
            else if (event.key === Qt.Key_Up && event.modifiers === Qt.AltModifier) entries.move(currentIndex, -1)
            else if (event.key === Qt.Key_Down && event.modifiers === Qt.AltModifier) entries.move(currentIndex, 1)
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
            required property var trackId
            required property string title
            required property string artist
            required property string album
            required property double seconds
            required property string format
            required property bool missing
            readonly property bool heard: playback.playing && row.trackId !== 0 && row.trackId === playback.trackId
            readonly property bool picked: entries.isChosen(row.entryId)
            width: entries.width
            height: 40
            color: row.picked ? Theme.chosen : over.hovered ? Theme.raised : "transparent"
            Accessible.role: Accessible.ListItem
            Accessible.name: [row.title].concat([row.artist, row.album].filter(s => s.length > 0)).concat([row.missing ? qsTr("the file is not there") : library.timeText(row.seconds)])
                             .concat(row.heard ? [qsTr("playing")] : []).join(", ")
            Accessible.focusable: true
            Accessible.selectable: true
            Accessible.selected: row.picked
            Accessible.onPressAction: if (!row.missing) playback.playPlaylist(page.list.playlistId, row.index, row.entryId)
            Ring { shown: row.ListView.isCurrentItem && entries.keysHere }
            Rectangle { visible: row.heard; width: 3; height: parent.height; color: Theme.signal }
            Label2 {
                id: place
                x: 12
                width: 30
                anchors.verticalCenter: parent.verticalCenter
                text: row.index + 1
                horizontalAlignment: Text.AlignRight
                font.pixelSize: Theme.normal
            }
            Text {
                anchors.left: place.right
                anchors.leftMargin: 16
                anchors.right: tail.left
                anchors.rightMargin: 16
                anchors.verticalCenter: parent.verticalCenter
                textFormat: Text.StyledText
                elide: Text.ElideRight
                color: row.missing ? Theme.faint : row.heard ? Theme.signal : Theme.paper
                font.pixelSize: Theme.normal
                text: {
                    const clean = s => s.replace(/&/g, "&amp;").replace(/</g, "&lt;")
                    const other = [row.artist, row.album].filter(s => s.length > 0).map(clean).join("  ·  ")
                    return clean(row.title) + (other.length > 0 ? "  <font color=\"" + (row.missing ? Theme.faint : Theme.dim) + "\">" + other + "</font>" : "")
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
                        visible: over.hovered && page.byHand         // a rule or a file decides what such a list holds, and in what order
                        text: modelData.word
                        caps: true
                        color: wordArea.containsMouse ? Theme.signal : Theme.dim
                        // keys: Alt+Up, Alt+Down, Delete, and the row's menu
                        MouseArea {
                            id: wordArea
                            anchors.fill: parent
                            anchors.margins: -6
                            hoverEnabled: true
                            onClicked: modelData.by === 0 ? library.removeFromPlaylist(page.list.playlistId, row.index)
                                                          : library.moveInPlaylist(page.list.playlistId, row.index, row.index + modelData.by)
                        }
                    }
                }
                Label2 {
                    text: row.missing ? qsTr("the file is not there") : row.format
                    width: 130
                    horizontalAlignment: Text.AlignRight
                    color: row.missing ? Theme.signal : Theme.dim
                }
                Label2 {
                    text: library.timeText(row.seconds)
                    width: 44
                    horizontalAlignment: Text.AlignRight
                    font.pixelSize: Theme.normal
                }
            }
            // To play from here; it ends where the words on the right begin, so that they can be clicked.
            // keys: Enter, the list's; Shift and Ctrl with the arrows and Space choose
            MouseArea { anchors.left: parent.left; anchors.right: tail.left; height: parent.height; onClicked: mouse => entries.clickedAt(row.index, mouse.modifiers); onDoubleClicked: if (!row.missing) playback.playPlaylist(page.list.playlistId, row.index, row.entryId) }
            HoverHandler { id: over }
            TapHandler { acceptedButtons: Qt.RightButton; onTapped: entries.rightClickedAt(row.index, row) }
        }
    }
}
