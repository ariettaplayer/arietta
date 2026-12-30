// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls.Basic
import "ViewKeys.js" as ViewKeys

// The album artists, or the composers (classical music: a composer's page lists the works), as a list or as tiles.
BrowsePage {
    navigationViews: [rows, tiles]
    id: page
    signal artistOpened(var personId)
    signal composerOpened(var personId)
    readonly property string heading: composers ? qsTr("Composers") : qsTr("Artists")
    // Which of the two is shown, kept between starts.
    property bool composers: playback.setting("artistsShown", "albumArtists") === "composers"
    function showComposers(yes) {
        page.composers = yes
        playback.setSetting("artistsShown", yes ? "composers" : "albumArtists")
    }
    // A list of names, or tiles with a picture each; kept between starts.
    property bool asTiles: playback.setting("artistsAs", "list") === "tiles"
    function showTiles(yes) {
        page.asTiles = yes
        playback.setSetting("artistsAs", yes ? "tiles" : "list")
    }
    // The composers of classical music, or every one (most of them writers of songs); kept too.
    Component.onCompleted: library.everyComposer = playback.setting("composersShown", "classical") === "all"
    function showEveryComposer(yes) {
        library.everyComposer = yes
        playback.setSetting("composersShown", yes ? "all" : "classical")
    }

    Flow {
        id: choice
        x: Theme.edge
        y: 12
        width: parent.width - 2 * Theme.edge
        spacing: 8
        TextButton {
            choice: true
            text: qsTr("Album artists")
            role: Accessible.PageTab
            lit: !page.composers
            onClicked: page.showComposers(false)
        }
        TextButton {
            choice: true
            text: qsTr("Composers")
            role: Accessible.PageTab
            lit: page.composers
            onClicked: page.showComposers(true)
        }
        Item { width: 24; height: 1; visible: page.composers }
        TextButton {
            choice: true
            visible: page.composers
            text: qsTr("Of classical music")
            lit: !library.everyComposer
            onClicked: page.showEveryComposer(false)
        }
        TextButton {
            choice: true
            visible: page.composers
            text: qsTr("Every composer")
            lit: library.everyComposer
            onClicked: page.showEveryComposer(true)
        }
        Item { width: 24; height: 1 }
        TextButton { choice: true; text: qsTr("List"); lit: !page.asTiles; onClicked: page.showTiles(false) }
        TextButton { choice: true; text: qsTr("Tiles"); lit: page.asTiles; onClicked: page.showTiles(true) }
    }
    // No composer of classical music: what makes one, instead of an empty page.
    Label2 {
        x: Theme.edge
        y: choice.y + choice.height + 24
        width: Math.min(page.width - 2 * Theme.edge, 860)
        visible: page.composers && !library.everyComposer && library.composers.count === 0
        wrapMode: Text.Wrap
        text: qsTr("No composer of classical music was found. A composer is listed here for a track that names its work (the WORK tag, which MusicBrainz Picard writes for classical recordings) or whose genre is classical music. “Every composer” lists the writers of songs too.")
    }

    // As a list, unless the listener wants tiles.
    // The tiles have a picture each: the cover of the first of their albums that has one, a size below an
    // album's own tile. Asked for by the tiles in view, as they come.
    GridView {
        id: tiles
        objectName: "artistTiles"
        // For the keys (ViewKeys.js): one stop for Tab, the arrows through the tiles, Enter opens the page.
        signal chosen(int index)
        signal menuAsked(int index, Item over)
        onChosen: index => { if (currentItem) page.opened(currentItem.personId) }
        readonly property int gutter: 16
        readonly property int columns: Math.max(2, Math.floor(width / Math.min(236, 168 + Math.max(0, width - 1050) * 0.04)))
        // (Of a picture; larger in a large window.)
        readonly property int side: Theme.compact ? 80 : Math.min(132, 104 + Math.max(0, width - 1050) * 0.03)
        anchors.fill: parent
        anchors.leftMargin: Theme.edge - gutter / 2
        anchors.rightMargin: Theme.edge - gutter / 2
        anchors.topMargin: choice.y + choice.height + 12
        cellWidth: Math.floor(width / columns)
        cellHeight: side + 2 * names.lineSpacing + 48
        visible: page.asTiles
        enabled: visible
        // (Nothing is made of what is not shown.)
        model: !page.asTiles ? null : page.composers ? library.composers : library.artists
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        activeFocusOnTab: count > 0
        keyNavigationEnabled: true
        highlightMoveDuration: 0
        Accessible.role: Accessible.List
        Accessible.name: page.composers ? qsTr("Composers") : qsTr("Artists")
        onActiveFocusChanged: if (activeFocus && count > 0 && (currentIndex < 0 || currentIndex >= count)) currentIndex = 0
        Keys.onPressed: event => { if (ViewKeys.press(tiles, event)) event.accepted = true }
        ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }
        FontMetrics { id: names; font.pixelSize: Theme.normal }
        // (Another cover may stand for somebody after a scan.)
        property int looked: 0
        Connections {
            target: library
            function onContentChanged() { ++tiles.looked }
        }
        delegate: Item {
            id: tile
            required property var personId
            required property string name
            required property int albums
            required property int tracks
            required property int index
            width: tiles.cellWidth
            height: tiles.cellHeight
            Accessible.role: Accessible.ListItem
            Accessible.name: tile.name + ", " + info.text
            Accessible.focusable: true
            Accessible.selected: GridView.isCurrentItem
            Accessible.onPressAction: page.opened(tile.personId)
            Column {
                anchors.fill: parent
                anchors.margins: tiles.gutter / 2
                spacing: 3
                Cover {
                    width: tiles.side
                    height: tiles.side
                    objectName: "artistPicture"
                    source: tiles.looked >= 0 ? library.coverOfPerson(tile.personId, page.composers) : ""
                    name: tile.name
                    Rectangle {
                        anchors.fill: parent
                        z: 3
                        color: "transparent"
                        border.color: Theme.signal
                        border.width: 2
                        visible: area.containsMouse || (tile.GridView.isCurrentItem && tiles.activeFocus)
                    }
                }
                Item { width: 1; height: 1 }
                Text {
                    textFormat: Text.PlainText
                    Accessible.ignored: true
                    width: parent.width
                    text: tile.name
                    color: area.containsMouse ? Theme.signal : Theme.paper
                    font.pixelSize: Theme.normal
                    wrapMode: Text.Wrap
                    maximumLineCount: 2
                    elide: Text.ElideRight
                }
                Label2 {
                    id: info
                    width: parent.width
                    text: qsTr("%n album(s)", "", tile.albums) + "  ·  " + qsTr("%n track(s)", "", tile.tracks)
                }
            }
            // keys: Enter, the tiles'
            MouseArea { id: area; anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor; onClicked: { tiles.currentIndex = tile.index; page.opened(tile.personId) } }
        }
    }
    KeyedList {
        id: rows
        objectName: "artistRows"
        visible: !page.asTiles
        enabled: visible
        anchors.fill: parent
        anchors.margins: Theme.edge - 12
        anchors.topMargin: choice.y + choice.height + 12
        model: page.asTiles ? null : page.composers ? library.composers : library.artists
        name: page.composers ? qsTr("Composers") : qsTr("Artists")
        onChosen: index => page.opened(currentItem.personId)
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }
        delegate: Rectangle {
            id: row
            required property var personId
            required property string name
            required property int albums
            required property int tracks
            required property int index
            width: rows.width
            height: 42
            color: area.containsMouse ? Theme.raised : "transparent"
            Accessible.role: Accessible.ListItem
            Accessible.name: row.name + ", " + info.text
            Accessible.focusable: true
            Accessible.selected: ListView.isCurrentItem
            Accessible.onPressAction: page.opened(row.personId)
            Ring { shown: row.ListView.isCurrentItem && rows.keysHere }
            Text {
                textFormat: Text.PlainText
                x: 12
                anchors.verticalCenter: parent.verticalCenter
                width: parent.width - 220
                text: row.name
                color: Theme.paper
                font.pixelSize: Theme.normal + 1
                elide: Text.ElideRight
            }
            Label2 {
                id: info
                anchors.right: parent.right
                anchors.rightMargin: 18
                anchors.verticalCenter: parent.verticalCenter
                text: qsTr("%n album(s)", "", row.albums) + "  ·  " + qsTr("%n track(s)", "", row.tracks)
            }
            // keys: Enter, the list's
            MouseArea { id: area; anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor; onClicked: { rows.clickedAt(row.index); page.opened(row.personId) } }
        }
    }
    function opened(personId) {
        if (page.composers) composerOpened(personId)
        else artistOpened(personId)
    }
}
