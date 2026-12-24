// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts

// Where to begin: the long tracks left in the middle, to go on with where they were left, and
// the albums played lately and added lately (LibraryStore::home). First in the rail, and the
// page Arietta opens at once the library has music.
Item {
    id: page
    readonly property string heading: qsTr("Home")
    signal albumOpened(var albumId)
    property var home: library.home()
    // Read anew when the library changes and when something was heard (the album played moves up).
    Connections {
        target: library
        function onContentChanged() { refresh.restart() }
        function onListeningChanged() { refresh.restart() }
    }
    Connections {
        target: playback
        function onTrackChanged() { refresh.restart() }
    }
    Timer { id: refresh; interval: 1500; onTriggered: page.home = library.home() }

    // What "play" goes on with first (the song Arietta was left on), then long tracks left in
    // the middle; the waiting one is not listed twice.
    readonly property var goOn: {
        const w = playback.waitingSong
        const rest = (home.goOn || []).filter(g => !w.trackId || g.trackId !== w.trackId)
        return w.title ? [w].concat(rest) : rest
    }
    readonly property bool nothing: goOn.length === 0 && (home.played || []).length === 0 && (home.added || []).length === 0

    // One row of albums: as many as fit the width.
    component AlbumRow: ColumnLayout {
        id: row
        property string title
        property var albums: []
        readonly property int tile: 150
        // As many as fit the page (the layout gives this row its width only after its first look).
        readonly property int fit: Math.max(1, Math.floor((page.width - 60 + 20) / (tile + 20)))
        visible: albums.length > 0
        spacing: 12
        Label2 {
            Layout.topMargin: 18
            text: row.title
            caps: true
            color: Theme.signal
            font.pixelSize: Theme.normal
        }
        Row {
            spacing: 20
            Repeater {
                model: row.albums.slice(0, row.fit)
                Item {
                    id: tileItem
                    required property var modelData
                    width: row.tile
                    height: tileColumn.implicitHeight
                    Column {
                        id: tileColumn
                        width: row.tile
                        spacing: 6
                        Cover {
                            width: row.tile
                            height: row.tile
                            source: tileItem.modelData.cover
                            name: tileItem.modelData.title
                            border.color: tileArea.containsMouse ? Theme.signal : "transparent"
                            border.width: 1
                        }
                        Text {
                            textFormat: Text.PlainText
                            width: row.tile
                            text: tileItem.modelData.title
                            color: tileArea.containsMouse ? Theme.signal : Theme.paper
                            font.pixelSize: Theme.normal
                            elide: Text.ElideRight
                        }
                        Text {
                            textFormat: Text.PlainText
                            width: row.tile
                            text: tileItem.modelData.artist
                            color: Theme.dim
                            font.pixelSize: Theme.small
                            elide: Text.ElideRight
                        }
                    }
                    Press {
                        id: tileArea
                        name: qsTr("%1 by %2").arg(tileItem.modelData.title).arg(tileItem.modelData.artist)
                        description: qsTr("Opens the album")
                        // One click opens the album, a double click plays it, as on the page of albums.
                        onActivated: {
                            const id = tileItem.modelData.albumId
                            page.albumOpened(id)
                            ApplicationWindow.window.atSecondClick(() => playback.playAlbum(id))
                        }
                    }
                }
            }
        }
    }

    Flickable {
        id: flick
        anchors.fill: parent
        anchors.margins: 24
        contentHeight: column.implicitHeight
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }
        ColumnLayout {
            id: column
            width: flick.width - 12
            spacing: 8

            // The song Arietta was left on, then long tracks left in the middle: each goes on where it was left.
            Label2 {
                visible: page.goOn.length > 0
                text: qsTr("Go on")
                caps: true
                color: Theme.signal
                font.pixelSize: Theme.normal
            }
            Repeater {
                model: page.goOn
                Item {
                    id: going
                    required property var modelData
                    Layout.fillWidth: true
                    Layout.maximumWidth: 900
                    implicitHeight: goingRow.implicitHeight
                    RowLayout {
                        id: goingRow
                        anchors.left: parent.left
                        anchors.right: parent.right
                        spacing: 14
                        Cover {
                            Layout.preferredWidth: 48
                            Layout.preferredHeight: 48
                            source: going.modelData.cover
                            name: going.modelData.album || going.modelData.title
                        }
                        ColumnLayout {
                            Layout.fillWidth: true
                            spacing: 2
                            Text {
                                textFormat: Text.PlainText
                                Layout.fillWidth: true
                                text: going.modelData.title
                                color: goArea.containsMouse ? Theme.signal : Theme.paper
                                font.pixelSize: Theme.normal
                                elide: Text.ElideRight
                            }
                            Text {
                                textFormat: Text.PlainText
                                Layout.fillWidth: true
                                text: [going.modelData.artist, going.modelData.album].filter(w => w.length > 0).join("  ·  ")
                                color: Theme.dim
                                font.pixelSize: Theme.small
                                elide: Text.ElideRight
                            }
                        }
                        Label2 {
                            text: going.modelData.placeText
                            font.pixelSize: Theme.normal
                        }
                        // How far it was heard.
                        Rectangle {
                            Layout.preferredWidth: 120
                            Layout.preferredHeight: 3
                            color: Theme.line
                            Rectangle {
                                width: parent.width * Math.min(1, going.modelData.place / Math.max(1, going.modelData.seconds))
                                height: parent.height
                                color: Theme.signal
                            }
                        }
                    }
                    Press {
                        id: goArea
                        name: qsTr("Go on with %1 at %2").arg(going.modelData.title).arg(going.modelData.placeText)
                        onActivated: going.modelData.waiting ? playback.togglePause() : playback.playTracks([going.modelData.trackId], 0)
                    }
                }
            }

            AlbumRow {
                Layout.fillWidth: true
                title: qsTr("Played lately")
                albums: page.home.played || []
            }
            AlbumRow {
                Layout.fillWidth: true
                title: qsTr("Added lately")
                albums: page.home.added || []
            }

            Label2 {
                visible: page.nothing
                Layout.topMargin: 18
                Layout.maximumWidth: 640
                wrapMode: Text.Wrap
                font.pixelSize: Theme.normal
                text: qsTr("What you add and play is here to go back to: the albums played and added lately, and long tracks left in the middle, to go on where you were.")
            }
            Item { Layout.preferredHeight: 24 }
        }
    }
}
