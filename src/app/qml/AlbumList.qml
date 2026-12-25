// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls.Basic

// Albums as lines: a small picture, title, artist, year, tracks, length, and what kind of
// audio it is. A click opens the album, a double click plays it; a click on a heading sorts.
// From the keyboard (KeyedList.qml): Enter opens, the menu key offers playing and queueing;
// Tab goes on to the headings.
KeyedList {
    id: list
    signal opened(var albumId)
    signal played(var albumId)
    signal queued(var albumId, bool next)
    name: qsTr("Albums")
    onChosen: index => { if (currentItem) list.opened(currentItem.albumId) }
    onMenuAsked: (index, over) => {
        const id = over.albumId
        const person = ApplicationWindow.window.artistId(over.artist)
        list.offer([{ text: qsTr("Open"), act: () => list.opened(id) },
                    { text: qsTr("Play"), act: () => list.played(id) },
                    { text: qsTr("Play next"), act: () => list.queued(id, true) },
                    { text: qsTr("Add to the queue"), act: () => list.queued(id, false) },
                    { text: qsTr("Show the folder"), act: () => library.showFolder(id) }].concat(
                        over.year > 0 ? [{ text: qsTr("Year: %1").arg(over.year), act: () => ApplicationWindow.window.related("year", over.year) }] : [],
                        person ? [{ text: qsTr("Open the artist"), act: () => ApplicationWindow.window.openArtist(person) }] : [],
                        (playback.setting("tools", []) || []).map(t => ({ text: qsTr("Open in %1").arg(t.name), act: () => library.runTool(t, 0, id) }))), over)
    }
    signal sortAsked(string key)
    property string sortedBy
    property bool down: false

    readonly property int gap: 16
    readonly property int yearWidth: Math.max(52, Theme.headingWidth(qsTr("Year")))
    readonly property int tracksWidth: Math.max(80, Theme.headingWidth(qsTr("Tracks")))
    readonly property int lengthWidth: Math.max(70, Theme.headingWidth(qsTr("Length")))
    readonly property int kindWidth: width > 900 ? 130 : 0
    readonly property real rest: width - 12 - 40 - yearWidth - tracksWidth - lengthWidth - kindWidth - 7 * gap
    readonly property real titleWidth: Math.max(80, rest * 0.55)
    readonly property real artistWidth: Math.max(60, rest * 0.45)

    clip: true
    boundsBehavior: Flickable.StopAtBounds
    ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

    // The headings stay in view while the list scrolls.
    headerPositioning: ListView.OverlayHeader
    header: Rectangle {
        z: 2
        width: list.width
        height: 32
        color: Theme.night
        Rectangle { anchors.bottom: parent.bottom; width: parent.width; height: 1; color: Theme.line }
        Row {
            anchors.verticalCenter: parent.verticalCenter
            x: 12 + 40 + list.gap
            spacing: list.gap
            SortHeading { width: list.titleWidth; text: qsTr("Title"); key: "title"; sortedBy: list.sortedBy; down: list.down; onAsked: key => list.sortAsked(key) }
            SortHeading { width: list.artistWidth; text: qsTr("Artist"); key: "artist"; sortedBy: list.sortedBy; down: list.down; onAsked: key => list.sortAsked(key) }
            SortHeading { width: list.yearWidth; text: qsTr("Year"); key: "year"; sortedBy: list.sortedBy; down: list.down; atEnd: true; onAsked: key => list.sortAsked(key) }
            SortHeading { width: list.tracksWidth; text: qsTr("Tracks"); key: "tracks"; sortedBy: list.sortedBy; down: list.down; atEnd: true; onAsked: key => list.sortAsked(key) }
            SortHeading { width: list.lengthWidth; text: qsTr("Length"); key: "length"; sortedBy: list.sortedBy; down: list.down; atEnd: true; onAsked: key => list.sortAsked(key) }
            SortHeading { visible: list.kindWidth > 0; width: list.kindWidth; text: qsTr("Kind"); key: "format"; sortedBy: list.sortedBy; down: list.down; onAsked: key => list.sortAsked(key) }
        }
    }

    delegate: Rectangle {
        id: line
        required property var albumId
        required property string title
        required property string artist
        required property int year
        required property string format
        required property int channels
        required property int tracks
        required property string cover
        required property double seconds
        required property int index
        readonly property bool heard: playback.playing && playback.albumId === line.albumId
        width: list.width
        height: Theme.compact ? 48 : 56
        color: area.containsMouse ? Theme.raised : "transparent"
        Accessible.role: Accessible.ListItem
        Accessible.name: [line.title, line.artist].concat(line.year > 0 ? [line.year] : []).concat([qsTr("%n track(s)", "", line.tracks), library.timeText(line.seconds)])
                         .concat(line.format.length > 0 ? [line.format] : []).concat(line.heard ? [qsTr("playing")] : []).join(", ")
        Accessible.focusable: true
        Accessible.selected: ListView.isCurrentItem
        Accessible.onPressAction: list.opened(line.albumId)
        Ring { shown: line.ListView.isCurrentItem && list.keysHere }
        Rectangle { visible: line.heard; width: 3; height: parent.height; color: Theme.signal }

        Row {
            z: 1
            x: 12
            anchors.verticalCenter: parent.verticalCenter
            spacing: list.gap
            Cover {
                width: 40
                height: width
                source: line.cover
                name: line.title
            }
            Text {
                textFormat: Text.PlainText
                width: list.titleWidth
                anchors.verticalCenter: parent.verticalCenter
                text: line.title
                color: line.heard ? Theme.signal : Theme.paper
                font.pixelSize: Theme.normal
                elide: Text.ElideRight
            }
            ArtistLink {
                width: list.artistWidth
                anchors.verticalCenter: parent.verticalCenter
                text: line.artist
                keyed: false
                font.pixelSize: Theme.normal
                elide: Text.ElideRight
            }
            Label2 {
                width: list.yearWidth
                anchors.verticalCenter: parent.verticalCenter
                horizontalAlignment: Text.AlignRight
                text: line.year > 0 ? line.year : ""
                font.underline: yearLink.containsMouse
                color: yearLink.containsMouse ? Theme.signal : Theme.dim
                Press {
                    id: yearLink
                    keyed: false
                    enabled: line.year > 0
                    onActivated: ApplicationWindow.window.related("year", line.year)
                }
                font.pixelSize: Theme.normal
            }
            Label2 {
                width: list.tracksWidth
                anchors.verticalCenter: parent.verticalCenter
                horizontalAlignment: Text.AlignRight
                text: line.tracks
                font.pixelSize: Theme.normal
            }
            Label2 {
                width: list.lengthWidth
                anchors.verticalCenter: parent.verticalCenter
                horizontalAlignment: Text.AlignRight
                text: library.timeText(line.seconds)
                font.pixelSize: Theme.normal
            }
            Label2 {
                visible: list.kindWidth > 0
                width: list.kindWidth
                anchors.verticalCenter: parent.verticalCenter
                text: line.format + (line.channels > 2 ? " · " + qsTr("%1 ch", "channels").arg(line.channels) : "")
            }
        }
        // keys: the list's (Enter, the menu key)
        MouseArea {
            id: area
            anchors.fill: parent
            hoverEnabled: true
            acceptedButtons: Qt.LeftButton | Qt.RightButton
            cursorShape: Qt.PointingHandCursor
            onClicked: mouse => {
                if (mouse.button === Qt.RightButton) return list.rightClickedAt(line.index, line)
                // One click opens the album, a double click plays it: its page is there by the second.
                const id = line.albumId
                list.clickedAt(line.index)
                list.opened(id)
                ApplicationWindow.window.atSecondClick(() => list.played(id))
            }
        }
    }
}
