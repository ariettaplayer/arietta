// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls.Basic

BrowsePage {
    navigationViews: [tiles]
    required property var personKey
    StackView.onActivated: library.showArtist(personKey)
    signal albumOpened(var albumId)
    readonly property string heading: library.artistName

    AlbumGrid {
        id: tiles
        anchors.fill: parent
        anchors.margins: 8
        model: library.artistAlbums
        actions: true
        onOpened: albumId => albumOpened(albumId)
        onPlayed: albumId => playback.playAlbum(albumId)
        onQueued: (albumId, next) => playback.queueAlbum(albumId, next)
        onAllPlayed: how => playback.playAlbums("artist", how)
    }
}
