// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Dialogs
import QtQuick.Layouts

BrowsePage {
    navigationViews: [tiles, rows]
    id: page
    signal albumOpened(var albumId)
    readonly property string heading: qsTr("Albums")
    readonly property bool inList: library.albumsView.list === true
    readonly property var sorts: [{ value: "artist", text: qsTr("By artist") }, { value: "title", text: qsTr("By title") }, { value: "year", text: qsTr("By year") },
                                  { value: "added", text: qsTr("By date added"), down: true }, { value: "played", text: qsTr("By last played"), down: true },
                                  { value: "plays", text: qsTr("By times played"), down: true }, { value: "rating", text: qsTr("By rating"), down: true },
                                  { value: "length", text: qsTr("By length"), down: true }, { value: "tracks", text: qsTr("By track count") },
                                  { value: "format", text: qsTr("By kind") }, { value: "random", text: qsTr("At random") }]

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 13
        anchors.bottomMargin: 0
        spacing: 10
        visible: !library.empty
        BrowseBar {
            id: bar
            Layout.fillWidth: true
            Layout.leftMargin: tiles.gutter / 2
            Layout.topMargin: 4
            which: "albums"
            sorts: page.sorts
            offersList: true
            plays: library.albums.count > 1 ? [{ text: qsTr("Play all"), how: 0 }, { text: qsTr("Albums at random"), how: 2 }, { text: qsTr("Tracks at random"), how: 1 }] : []
            onPlayed: how => playback.playAlbums("all", how)
            count: {
                const n = library.albums.count, all = library.albumsAll
                return n === all ? qsTr("%n album(s)", "", all) : qsTr("%1 of %n album(s)", "", all).arg(n)
            }
        }
        AlbumGrid {
            id: tiles
            gutter: 14
            visible: !page.inList && count > 0
            Layout.fillWidth: true
            Layout.fillHeight: true
            model: library.albums
            onOpened: albumId => page.albumOpened(albumId)
            onPlayed: albumId => playback.playAlbum(albumId)
            onQueued: (albumId, next) => playback.queueAlbum(albumId, next)
        }
        AlbumList {
            id: rows
            visible: page.inList && count > 0
            Layout.fillWidth: true
            Layout.fillHeight: true
            model: library.albums
            sortedBy: library.albumsView.sort ?? "artist"
            down: library.albumsView.down ?? false
            onSortAsked: key => bar.sortBy(key)
            onOpened: albumId => page.albumOpened(albumId)
            onPlayed: albumId => playback.playAlbum(albumId)
            onQueued: (albumId, next) => playback.queueAlbum(albumId, next)
        }
        // Nothing is left by what was chosen.
        Item {
            visible: library.albums.count === 0
            Layout.fillWidth: true
            Layout.fillHeight: true
            Column {
                anchors.centerIn: parent
                spacing: 14
                Label2 {
                    anchors.horizontalCenter: parent.horizontalCenter
                    text: qsTr("No album matches these choices")
                    font.pixelSize: Theme.large
                    font.weight: Font.Light
                }
                TextButton {
                    anchors.horizontalCenter: parent.horizontalCenter
                    text: qsTr("Show all")
                    onClicked: bar.clear()
                }
            }
        }
    }
    FolderDialog {
        id: musicChooser
        title: qsTr("Where is your music?")
        onAccepted: library.addFolder(selectedFolder)
    }
    // A library with nothing in it yet: say what to do.
    Column {
        visible: library.empty
        anchors.centerIn: parent
        spacing: 18
        Image {
            anchors.horizontalCenter: parent.horizontalCenter
            source: Theme.mark
            sourceSize.height: 96
        }
        Text {
            textFormat: Text.PlainText
            anchors.horizontalCenter: parent.horizontalCenter
            text: library.scanning ? library.scanText : qsTr("Tell Arietta where your music is.")
            color: Theme.paper
            font.family: Theme.face
            font.pixelSize: Theme.large
            font.weight: Font.Light
        }
        TextButton {
            anchors.horizontalCenter: parent.horizontalCenter
            visible: !library.scanning
            text: qsTr("Choose a folder")
            strong: true
            onClicked: musicChooser.open()
        }
    }
}
