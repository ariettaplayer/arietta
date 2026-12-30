// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls.Basic

// Tracks, one line each. `withAlbum`: the album stands beside the title (search results).
// From the keyboard (KeyedList.qml): Enter plays from the track, the menu key offers the rest,
// 1 to 5 rate it and 0 takes the rating away (all those chosen, where it is one of them).
// Several are chosen as KeyedList.qml says, and what can be done with them is offered.
KeyedList {
    id: list
    property bool withAlbum: false
    property bool withFormat: withAlbum    // each track's kind and quality (an album's own page: where they differ)
    readonly property int playsWidth: Math.max(70, Theme.wordWidth(qsTr("%n play(s)", "", 888)))
    property bool withPlays: false         // how often each was played (an album's own page)
    property string albumArtist
    signal played(int row)
    signal queued(var trackId, bool next)
    signal listed(var trackId)         // "into a playlist" was asked for a track
    property var above: null           // what Up from the first row goes to: a function that says it (the folders above a folder's tracks)

    clip: true
    boundsBehavior: Flickable.StopAtBounds
    ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }
    name: qsTr("Tracks")
    keyRole: "trackId"
    // The tracks heard for those listed (an album's own page: their other form, where it is chosen).
    property var heardFor: trackIds => trackIds
    manyDeeds: () => list.trackDeeds(() => list.chosenValues("trackId"), () => list.heardFor(list.chosenValues("trackId")))

    onChosen: index => list.played(index)
    onMenuAsked: (index, over) => {
        const id = over.trackId
        list.offer([{ text: qsTr("Play from here"), act: () => {
                        const at = list.placeOf(id, index)
                        if (at >= 0) list.played(at)
                        else playback.playTracks([id], 0)          // (no longer among those shown: it alone)
                    } },
                    { text: qsTr("Play next"), act: () => list.queued(id, true) },
                    { text: qsTr("Add to the queue"), act: () => list.queued(id, false) },
                    { text: qsTr("Add to a playlist…"), act: () => list.listed(id) },
                    { text: qsTr("Show the file"), act: () => library.showFile(id) }].concat(ApplicationWindow.window.noteDeeds(id, over.title), ApplicationWindow.window.trackLinks(id, list.withAlbum), (playback.setting("tools", []) || []).map(t => ({ text: qsTr("Open in %1").arg(t.name), act: () => library.runTool(t, id, 0) }))), over.line)
    }
    onOtherKey: event => {
        if (event.modifiers !== Qt.NoModifier || !currentItem) return
        const over = event.key === Qt.Key_Up && currentIndex === 0 && above ? above() : null
        if (over) {
            over.forceActiveFocus(Qt.BacktabFocusReason)
            event.accepted = true
            return
        }
        if (event.key >= Qt.Key_0 && event.key <= Qt.Key_5) {
            if (many && isChosenAt(currentIndex)) playback.rateTracks(chosenValues("trackId"), (event.key - Qt.Key_0) * 2)
            else library.rate(currentItem.trackId, (event.key - Qt.Key_0) * 2)
            event.accepted = true
        }
    }

    delegate: Column {
        id: row
        required property int index
        required property var trackId
        required property int number
        required property string title
        required property string artist
        required property string album
        required property double seconds
        required property string format
        required property string discHeader
        required property bool guessed
        required property int rating
        required property int plays
        required property string note
        readonly property bool heard: playback.playing && row.trackId === playback.trackId
        readonly property bool picked: list.isChosen(row.trackId)
        readonly property alias line: line
        width: list.width
        Accessible.role: Accessible.ListItem
        Accessible.name: {
            const words = [row.title]
            if (row.artist.length > 0 && row.artist !== list.albumArtist) words.push(row.artist)
            if (list.withAlbum && row.album.length > 0) words.push(row.album)
            words.push(library.timeText(row.seconds))
            if (row.rating > 0) words.push(qsTr("rated %1 of 5").arg(row.rating / 2))
            if (row.note.length > 0) words.push(qsTr("note: %1").arg(row.note))
            if (list.withPlays && row.plays > 0) words.push(qsTr("%n play(s)", "", row.plays))
            if (list.withFormat && !list.withAlbum) words.push(row.format)
            if (row.heard) words.push(qsTr("playing"))
            return (row.number > 0 && !list.withAlbum ? row.number + ". " : "") + words.join(", ")
        }
        Accessible.focusable: true
        Accessible.selectable: true
        Accessible.selected: row.picked
        Accessible.onPressAction: list.played(row.index)

        Label2 {
            visible: row.discHeader.length > 0
            text: row.discHeader
            caps: true
            color: Theme.signal
            topPadding: 18
            bottomPadding: 6
            leftPadding: 12
        }
        Rectangle {
            id: line
            width: parent.width
            height: Theme.compact ? 38 : 44
            color: row.picked ? Theme.chosen : over.hovered ? Theme.raised : "transparent"
            Behavior on color { ColorAnimation { duration: 90 } }
            Ring { shown: row.ListView.isCurrentItem && list.keysHere }
            Rectangle { visible: row.heard; width: 3; height: parent.height; color: Theme.signal }
            Label2 {
                id: number
                x: 12
                width: 30
                anchors.verticalCenter: parent.verticalCenter
                text: row.number > 0 && !list.withAlbum ? row.number : ""      // a number means something within its album only
                horizontalAlignment: Text.AlignRight
                font.pixelSize: Theme.normal
            }
            Text {
                anchors.left: number.right
                anchors.leftMargin: 16
                anchors.right: tail.left
                anchors.rightMargin: 16
                anchors.verticalCenter: parent.verticalCenter
                textFormat: Text.StyledText
                elide: Text.ElideRight
                color: row.heard ? Theme.signal : Theme.paper
                font.pixelSize: Theme.normal
                // The artist only where it is not the album's; the album only in lists across albums.
                text: {
                    let line = row.title.replace(/&/g, "&amp;").replace(/</g, "&lt;")
                    const other = []
                    if (row.artist.length > 0 && row.artist !== list.albumArtist) other.push(row.artist)
                    if (list.withAlbum && row.album.length > 0) other.push(row.album)
                    if (other.length > 0) line += "  <font color=\"" + Theme.dim + "\">" + other.join("  ·  ").replace(/&/g, "&amp;").replace(/</g, "&lt;") + "</font>"
                    return line
                }
            }
            Row {
                id: tail
                anchors.right: parent.right
                anchors.rightMargin: 16
                anchors.verticalCenter: parent.verticalCenter
                spacing: 16
                Label2 {
                    visible: over.hovered && list.width >= 740
                    text: qsTr("+ playlist")
                    caps: true
                    color: listArea.containsMouse ? Theme.signal : Theme.dim
                    // keys: the row's menu (the menu key), which offers the same
                    MouseArea {
                        id: listArea
                        anchors.fill: parent
                        anchors.margins: -6
                        hoverEnabled: true
                        onClicked: list.listed(row.trackId)
                    }
                }
                Label2 {
                    visible: over.hovered && list.width >= 740
                    text: qsTr("next")
                    caps: true
                    color: nextArea.containsMouse ? Theme.signal : Theme.dim
                    // keys: the row's menu
                    MouseArea {
                        id: nextArea
                        anchors.fill: parent
                        anchors.margins: -6
                        hoverEnabled: true
                        onClicked: list.queued(row.trackId, true)
                    }
                }
                Label2 {
                    visible: over.hovered && list.width >= 740
                    text: qsTr("+ queue")
                    caps: true
                    color: queueArea.containsMouse ? Theme.signal : Theme.dim
                    // keys: the row's menu
                    MouseArea {
                        id: queueArea
                        anchors.fill: parent
                        anchors.margins: -6
                        hoverEnabled: true
                        onClicked: list.queued(row.trackId, false)
                    }
                }
                // A note of the listener's own: its words under the pointer, a click to change it.
                Label2 {
                    visible: row.note.length > 0 && list.width >= 470
                    text: qsTr("note")
                    caps: true
                    color: noteArea.containsMouse ? Theme.signal : Theme.paper
                    // keys: the row's menu, "Change the note…"; a screen reader hears the note with the row
                    MouseArea {
                        id: noteArea
                        anchors.fill: parent
                        anchors.margins: -6
                        hoverEnabled: true
                        onClicked: ApplicationWindow.window.editNote("track", row.trackId, row.title)
                    }
                    ToolTip.visible: noteArea.containsMouse
                    ToolTip.delay: 300
                    ToolTip.text: row.note
                }
                // The rating: there for a track that has one, and under the pointer to give one.
                Rating {
                    keyed: false
                    Accessible.ignored: true
                    anchors.verticalCenter: parent.verticalCenter
                    visible: list.width >= 410
                    opacity: row.rating > 0 || over.hovered ? 1 : 0
                    value: row.rating
                    onRated: value => library.rate(row.trackId, value)
                }
                Label2 {
                    visible: list.withPlays && list.width >= 550
                    text: row.plays > 0 ? qsTr("%n play(s)", "", row.plays) : ""
                    width: list.playsWidth
                    horizontalAlignment: Text.AlignRight
                }
                Label2 {
                    visible: list.withFormat && list.width >= 470
                    text: row.format
                    width: 86
                    horizontalAlignment: Text.AlignRight
                }
                Label2 {
                    text: library.timeText(row.seconds)
                    width: 44
                    horizontalAlignment: Text.AlignRight
                    font.pixelSize: Theme.normal
                }
            }
            // To play from here. It ends where the words on the right begin: laid over them (as
            // it was in lists that show the album too, where the row of words is longer) it
            // took the clicks meant for the first of them.
            // keys: Enter, the list's (KeyedList.qml); Shift and Ctrl with the arrows and Space choose
            MouseArea {
                id: area
                anchors.left: parent.left
                anchors.right: tail.left
                height: parent.height
                hoverEnabled: true
                onClicked: mouse => list.clickedAt(row.index, mouse.modifiers)
                onDoubleClicked: list.played(row.index)
            }
            // The whole line, the words on its right included.
            HoverHandler { id: over }
            TapHandler { acceptedButtons: Qt.RightButton; onTapped: list.rightClickedAt(row.index, row) }
        }
    }
}
