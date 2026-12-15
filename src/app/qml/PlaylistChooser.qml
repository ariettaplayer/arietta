// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls.Basic

// Where to put music: into one of the playlists, or into a new one. What is put there is said
// before it is opened: tracks, an album, or the queue as it stands.
Popup {
    id: chooser
    property var tracks: []
    property var album: 0
    property bool fromQueue: false

    function ask(someTracks, anAlbum, theQueue) {
        tracks = someTracks
        album = anAlbum
        fromQueue = theQueue
        name.text = ""
        open()
    }
    function put(playlistId) {
        if (fromQueue) playback.addQueueToPlaylist(playlistId)
        else if (album) library.addAlbumToPlaylist(playlistId, album)
        else library.addTracksToPlaylist(playlistId, tracks)
        close()
    }
    function putIntoNew() {
        if (name.text.trim().length === 0) return
        if (fromQueue) {
            playback.saveQueueAsPlaylist(name.text)
            close()
        } else {
            put(library.newPlaylist(name.text))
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
        ListView {
            id: lists
            width: parent.width
            height: Math.min(contentHeight, 260)
            visible: count > 0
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
                    onActivated: chooser.put(row.playlistId)
                }
            }
        }
        Row {
            spacing: 8
            Field {
                id: name
                width: 240
                hint: qsTr("A new playlist")
                onAccepted: chooser.putIntoNew()
            }
            TextButton { text: qsTr("Make"); strong: true; onClicked: chooser.putIntoNew() }
        }
    }
    onOpened: name.take()
}
