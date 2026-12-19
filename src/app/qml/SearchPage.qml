// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts

// What the words found: artists, albums, tracks.
BrowsePage {
    id: page
    navigationViews: [tiles, tracks]
    signal albumOpened(var albumId)
    signal artistOpened(var personId)
    readonly property string heading: qsTr("Search")
    readonly property bool isSearch: true      // (the heading is in the listener's language)
    required property bool pending
    readonly property bool nothing: library.foundArtists.count + library.foundAlbums.count + library.foundTracks.count === 0

    Label2 {
        anchors.centerIn: parent
        visible: !page.pending && page.nothing
        text: qsTr("Nothing found")
        font.pixelSize: Theme.large
        font.weight: Font.Light
    }
    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 16
        spacing: 10
        visible: !page.pending && !page.nothing

        Flow {
            Layout.fillWidth: true
            spacing: 8
            visible: library.foundArtists.count > 0
            Repeater {
                model: library.foundArtists
                TextButton {
                    required property var personId
                    required property string name
                    text: name
                    onClicked: page.artistOpened(personId)
                }
            }
        }
        AlbumGrid {
            id: tiles
            Layout.fillWidth: true
            Layout.preferredHeight: Math.min(cellHeight * Math.ceil(count / columns), cellHeight)
            visible: count > 0
            model: library.foundAlbums
            onOpened: albumId => page.albumOpened(albumId)
            onPlayed: albumId => playback.playAlbum(albumId)
            onQueued: (albumId, next) => playback.queueAlbum(albumId, next)
        }
        TrackList {
            id: tracks
            Layout.fillWidth: true
            Layout.fillHeight: true
            withAlbum: true
            model: library.foundTracks
            // A track that is found plays with the others that were found behind it.
            onPlayed: row => {
                const ids = []
                for (let i = 0; i < library.foundTracks.count; ++i) ids.push(library.foundTracks.value(i, "trackId"))
                playback.playTracks(ids, row)
            }
            onQueued: (trackId, next) => playback.queueTrack(trackId, next)
            onListed: trackId => ApplicationWindow.window.choosePlaylist([trackId], 0, false)
        }
    }
}
