// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls.Basic

// The album artists, or the composers (classical music: a composer's page lists the works).
BrowsePage {
    navigationViews: [list]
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
    // The composers of classical music, or every one (most of them writers of songs); kept too.
    Component.onCompleted: library.everyComposer = playback.setting("composersShown", "classical") === "all"
    function showEveryComposer(yes) {
        library.everyComposer = yes
        playback.setSetting("composersShown", yes ? "all" : "classical")
    }

    Flow {
        id: choice
        x: 24
        y: 12
        width: parent.width - 48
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
    }
    // No composer of classical music: what makes one, instead of an empty page.
    Label2 {
        x: 36
        y: choice.y + choice.height + 24
        width: Math.min(page.width - 72, 860)
        visible: page.composers && !library.everyComposer && library.composers.count === 0
        wrapMode: Text.Wrap
        text: qsTr("No composer of classical music was found. A composer is listed here for a track that names its work (the WORK tag, which MusicBrainz Picard writes for classical recordings) or whose genre is classical music. “Every composer” lists the writers of songs too.")
    }

    KeyedList {
        id: list
        anchors.fill: parent
        anchors.margins: 12
        anchors.topMargin: choice.y + choice.height + 12
        model: page.composers ? library.composers : library.artists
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
            width: list.width
            height: 42
            color: area.containsMouse ? Theme.raised : "transparent"
            Accessible.role: Accessible.ListItem
            Accessible.name: row.name + ", " + info.text
            Accessible.focusable: true
            Accessible.selected: ListView.isCurrentItem
            Accessible.onPressAction: page.opened(row.personId)
            Ring { shown: row.ListView.isCurrentItem && list.keysHere }
            Text {
                textFormat: Text.PlainText
                x: 14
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
            MouseArea { id: area; anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor; onClicked: { list.clickedAt(row.index); page.opened(row.personId) } }
        }
    }
    function opened(personId) {
        if (page.composers) composerOpened(personId)
        else artistOpened(personId)
    }
}
