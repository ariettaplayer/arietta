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
        anchors.margins: Theme.edge
        spacing: 10
        visible: !page.pending && !page.nothing

        // The artists: two lines of them (a common word finds dozens, whose names filled the window
        // and left no room for the albums and the tracks), the rest when asked for.
        RowLayout {
            Layout.fillWidth: true
            spacing: 8
            visible: library.foundArtists.count > 0

            Flickable {
                id: artists
                objectName: "foundArtists"
                property bool all: false
                readonly property real twoLines: 2 * 34 + names.spacing
                readonly property bool more: names.implicitHeight > twoLines
                Layout.fillWidth: true
                Layout.preferredHeight: Math.min(names.implicitHeight, all ? Math.max(twoLines, page.height * 0.45) : twoLines)
                contentHeight: all ? names.implicitHeight : height
                contentWidth: width
                interactive: all
                clip: true
                boundsBehavior: Flickable.StopAtBounds
                ScrollBar.vertical: ScrollBar { policy: artists.contentHeight > artists.height ? ScrollBar.AsNeeded : ScrollBar.AlwaysOff }
                onAllChanged: contentY = 0

                Flow {
                    id: names
                    width: artists.width
                    spacing: 8
                    Repeater {
                        model: library.foundArtists
                        TextButton {
                            required property var personId
                            required property string name
                            text: name
                            enabled: artists.all || y < artists.twoLines      // Tab passes over those out of view
                            onClicked: page.artistOpened(personId)
                        }
                    }
                }
                Connections {
                    target: library.foundArtists
                    function onModelReset() { artists.all = false }
                }
            }
            TextButton {
                Layout.alignment: Qt.AlignTop
                visible: artists.more
                choice: true
                text: artists.all ? qsTr("Fewer artists") : qsTr("More artists")
                onClicked: artists.all = !artists.all
            }
        }
        AlbumGrid {
            id: tiles
            Layout.fillWidth: true
            Layout.preferredHeight: Math.min(cellHeight * Math.ceil(count / columns), cellHeight)
            // (Its covers stand on the line of the page: half a gutter lies beside each.)
            Layout.leftMargin: -gutter / 2
            Layout.rightMargin: -gutter / 2
            gutter: 14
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
            Layout.leftMargin: -12
            Layout.rightMargin: -12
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
