// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls.Basic

BrowsePage {
    navigationViews: [tiles]
    required property var personKey
    StackView.onActivated: library.showArtist(personKey)
    signal albumOpened(var albumId)
    readonly property string heading: ""
    readonly property string pageName: library.artistName   // (the name stands on the page itself, as an album's title does)

    AlbumGrid {
        id: tiles
        anchors.fill: parent
        // (The covers stand on the line of the headings, six to a row at the usual width, as on the page of albums.)
        anchors.margins: Theme.edge - gutter / 2
        gutter: 14
        model: library.artistAlbums
        title: library.artistName
        about: count > 0 ? qsTr("%n album(s)", "", count) + "  ·  " + qsTr("%n track(s)", "", library.artistTracks) : ""
        actions: true
        onOpened: albumId => albumOpened(albumId)
        onPlayed: albumId => playback.playAlbum(albumId)
        onQueued: (albumId, next) => playback.queueAlbum(albumId, next)
        onAllPlayed: how => playback.playAlbums("artist", how)
    }
}
