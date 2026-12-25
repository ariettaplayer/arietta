// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls.Basic

// Where to put music: into one of the playlists, or into a new one. What is put there is said
// before it is opened: tracks, an album (its tracks too, where they are those of its other
// form), or the queue as it stands.
Popup {
    id: chooser
    property var tracks: []
    property var album: 0
    property bool fromQueue: false
    readonly property var whole: tracks.length === 0 ? album : 0

    // Where some of what is put there is in the playlist already, that is asked about first.
    property var asking: null          // {playlistId, name, there, of}

    function ask(someTracks, anAlbum, theQueue) {
        tracks = someTracks
        album = anAlbum
        fromQueue = theQueue
        asking = null
        name.text = ""
        open()
    }
    function put(playlistId, listName) {
        const already = fromQueue ? playback.queueAlreadyIn(playlistId) : library.alreadyInPlaylist(playlistId, tracks, whole)
        if (already.there > 0) {
            asking = { playlistId: playlistId, name: listName, there: already.there, of: already.of }
            Qt.callLater(() => leaveOut.take())
            return
        }
        putAll(playlistId, false)
    }
    function putAll(playlistId, leaveOutThere) {
        if (fromQueue) playback.addQueueToPlaylist(playlistId, leaveOutThere)
        else if (whole) library.addAlbumToPlaylist(playlistId, whole, leaveOutThere)
        else library.addTracksToPlaylist(playlistId, tracks, leaveOutThere)
        asking = null
        close()
    }
    function putIntoNew() {
        if (name.text.trim().length === 0) return
        if (fromQueue) {
            playback.saveQueueAsPlaylist(name.text)
            close()
        } else {
            putAll(library.newPlaylist(name.text), false)
        }
    }

    modal: true
    focus: true
    anchors.centerIn: Overlay.overlay
    width: 380
    padding: 18
    background: Rectangle { color: Theme.panel; border.color: Theme.line }
    Overlay.modal: Rectangle { color: "#99000000" }

    contentItem: Column {
        spacing: 12
        Label2 {
            text: chooser.fromQueue ? qsTr("The queue, as a playlist") : chooser.album ? qsTr("The album, into a playlist") : qsTr("Into a playlist")
            caps: true
            color: Theme.signal
        }
        // In the playlist already: leave those out, or put them in again.
        Column {
            visible: chooser.asking !== null
            width: parent.width
            spacing: 12
            Text {
                objectName: "alreadyThere"
                textFormat: Text.PlainText
                width: parent.width
                wrapMode: Text.Wrap
                color: Theme.paper
                font.pixelSize: Theme.normal
                text: {
                    const a = chooser.asking
                    if (!a) return ""
                    if (a.there >= a.of) return a.of === 1 ? qsTr("This track is in “%1” already.").arg(a.name) : qsTr("All %n of these tracks are in “%1” already.", "", a.of).arg(a.name)
                    return qsTr("%n of these tracks are in “%1” already.", "", a.there).arg(a.name)
                }
            }
            Flow {
                width: parent.width
                spacing: 8
                TextButton {
                    id: leaveOut
                    strong: true
                    text: chooser.asking && chooser.asking.there >= chooser.asking.of ? qsTr("Leave it as it is") : qsTr("Add only the others")
                    onClicked: chooser.putAll(chooser.asking.playlistId, true)
                }
                TextButton {
                    text: qsTr("Add them again")
                    name: qsTr("Add them again, so that they are in it twice")
                    onClicked: chooser.putAll(chooser.asking.playlistId, false)
                }
                TextButton { text: qsTr("Back"); onClicked: chooser.asking = null }
            }
        }
        ListView {
            id: lists
            width: parent.width
            height: Math.min(contentHeight, 260)
            visible: count > 0 && chooser.asking === null
            model: library.playlists
            clip: true
            boundsBehavior: Flickable.StopAtBounds
            ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }
            delegate: Rectangle {
                id: row
                required property var playlistId
                required property string name
                required property int entries
                required property bool smart
                required property bool found
                // Nothing is put by hand into a playlist that keeps itself, nor into one found in
                // the music folders (its file says what is in it): they are not offered.
                readonly property bool offered: !smart && !found
                visible: offered
                width: lists.width
                height: offered ? 36 : 0
                color: rowArea.containsMouse ? Theme.raised : "transparent"
                Text {
                    textFormat: Text.PlainText
                    x: 10
                    width: parent.width - 100
                    anchors.verticalCenter: parent.verticalCenter
                    text: row.name
                    color: Theme.paper
                    font.pixelSize: Theme.normal
                    elide: Text.ElideRight
                }
                Label2 {
                    anchors.right: parent.right
                    anchors.rightMargin: 10
                    anchors.verticalCenter: parent.verticalCenter
                    text: qsTr("%n track(s)", "", row.entries)
                }
                Press {
                    id: rowArea
                    enabled: row.offered
                    name: qsTr("Into %1").arg(row.name)
                    description: qsTr("%n track(s)", "", row.entries)
                    onActivated: chooser.put(row.playlistId, row.name)
                }
            }
        }
        Row {
            visible: chooser.asking === null
            spacing: 8
            Field {
                id: name
                least: 240
                hint: qsTr("A new playlist")
                onAccepted: chooser.putIntoNew()
            }
            TextButton { text: qsTr("Make"); strong: true; onClicked: chooser.putIntoNew() }
        }
    }
    onOpened: name.take()
}
