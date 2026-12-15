// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts

// One album: its picture, what it is, and its tracks.
Item {
    id: page
    readonly property var album: library.album
    readonly property string heading: ""
    readonly property string pageName: album ? album.title : ""   // (the title stands on the page itself, not in the head)
    property bool otherForm: false     // the multichannel form of a disc that has two
    // The picture as large as the page allows, within reason.
    readonly property int side: Math.round(Math.max(260, Math.min(420, (page.width - 48) * 0.3)))
    // What is done with an album less often: under "More…", a menu as an album tile's.
    function offerMore(over) {
        const id = page.album.albumId
        more.offer([{ text: qsTr("Add to a playlist…"), act: () => ApplicationWindow.window.choosePlaylist([], id, false) },
                    // Wrong or missing names are put right in the library; the files are left as they are.
                    { text: qsTr("Edit tags"), act: () => ApplicationWindow.window.openNames(id) },
                    // Copies in another kind of file (for a phone, a car, a player without DSD); the music stays as it is.
                    { text: qsTr("Write as other files"), act: () => ApplicationWindow.window.openConvert({ albumId: id, otherForm: page.otherForm }) },
                    { text: qsTr("Show the folder"), act: () => library.showFolder(id) }].concat((playback.setting("tools", []) || []).map(t => ({ text: qsTr("Open in %1").arg(t.name), act: () => library.runTool(t, 0, id) }))), over)
    }
    RowMenu { id: more }

    RowLayout {
        anchors.fill: parent
        anchors.margins: 24
        spacing: 28

        ColumnLayout {
            Layout.alignment: Qt.AlignTop
            Layout.preferredWidth: page.side
            Layout.maximumWidth: page.side
            spacing: 10
            Cover {
                Layout.preferredWidth: page.side
                Layout.preferredHeight: page.side
                source: page.album.cover ?? ""
                name: page.album.title ?? ""
            }
            Text {
                textFormat: Text.PlainText
                Layout.fillWidth: true
                Layout.topMargin: 8
                text: page.album.title ?? ""
                color: Theme.paper
                font.pixelSize: Theme.large
                wrapMode: Text.Wrap
                maximumLineCount: 3
                elide: Text.ElideRight
            }
            Text {
                textFormat: Text.PlainText
                Layout.fillWidth: true
                text: page.album.artist ?? ""
                color: Theme.signal
                font.pixelSize: Theme.normal + 1
                elide: Text.ElideRight
            }
            Label2 {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                text: {
                    const a = page.album
                    const parts = []
                    if (a.year > 0) parts.push(a.year)
                    parts.push(qsTr("%n track(s)", "", a.tracks))
                    if (a.discs > 1) parts.push(qsTr("%n disc(s)", "", a.discs))
                    parts.push(a.duration)
                    return parts.join("  ·  ")
                }
            }
            Label2 {
                Layout.fillWidth: true
                text: (page.album.format ?? "") + (page.album.otherForm ? "  ·  " + qsTr("stereo and %1 channels").arg(page.album.channels) : "")
                color: Theme.paper
            }
            RowLayout {
                Layout.topMargin: 10
                spacing: 8
                TextButton { text: qsTr("Play"); strong: true; onClicked: playback.playAlbum(page.album.albumId, 0, page.otherForm) }
                TextButton { text: qsTr("Next"); onClicked: { playback.queueAlbum(page.album.albumId, true); said(qsTr("is next")) } }
                TextButton { text: qsTr("Queue"); onClicked: { playback.queueAlbum(page.album.albumId, false); said(qsTr("added")) } }
                TextButton {
                    id: moreButton
                    text: qsTr("More…")
                    name: qsTr("More for this album")
                    onClicked: page.offerMore(moreButton)
                }
            }
            TextButton {
                choice: true
                visible: page.album.otherForm === true
                text: page.otherForm ? qsTr("%1 channels").arg(page.album.channels) : qsTr("Stereo")
                lit: page.otherForm
                onClicked: page.otherForm = !page.otherForm
            }
            Item { Layout.fillHeight: true }
        }
        TrackList {
            Layout.fillWidth: true
            Layout.fillHeight: true
            model: library.albumTracks
            albumArtist: page.album.artist ?? ""
            withFormat: page.album.formats === true
            withPlays: true
            onPlayed: row => playback.playAlbum(page.album.albumId, row, page.otherForm)
            onQueued: (trackId, next) => playback.queueTrack(trackId, next)
            onListed: trackId => ApplicationWindow.window.choosePlaylist([trackId], 0, false)
        }
    }
}
