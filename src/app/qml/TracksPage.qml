// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts

// Every track of the library as a table: narrowed by the choices above it, sorted by any of
// its columns. A double click plays the list from that track; the album's name opens it.
Item {
    id: page
    signal albumOpened(var albumId)
    readonly property string heading: qsTr("Tracks")
    readonly property var sorts: [{ value: "", text: qsTr("In album order") }, { value: "title", text: qsTr("By title") }, { value: "artist", text: qsTr("By artist") },
                                  { value: "album", text: qsTr("By album") }, { value: "year", text: qsTr("By year") }, { value: "length", text: qsTr("By length"), down: true },
                                  { value: "format", text: qsTr("By kind") }, { value: "rating", text: qsTr("By rating"), down: true },
                                  { value: "plays", text: qsTr("By times played"), down: true }, { value: "played", text: qsTr("By last played"), down: true },
                                  { value: "added", text: qsTr("By date added"), down: true }, { value: "random", text: qsTr("At random") }]
    readonly property string sortedBy: library.tracksView.sort ?? ""
    readonly property bool down: library.tracksView.down ?? false

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 8
        spacing: 6
        BrowseBar {
            id: bar
            Layout.fillWidth: true
            Layout.leftMargin: 8
            Layout.topMargin: 8
            which: "tracks"
            sorts: page.sorts
            count: qsTr("%n track(s)", "", library.tracks.count) + " · " + library.tracksTime
            plays: library.tracks.count > 1 ? [{ text: qsTr("Play all"), how: 0 }, { text: qsTr("Tracks at random"), how: 1 }] : []
            onPlayed: how => playback.playShownTracks(0, how)
        }
        // From the keyboard (KeyedList.qml): Enter plays the list from a track, the menu key offers
        // the rest (its album too), 1 to 5 rate it and 0 takes the rating away; Tab goes on to
        // the headings, which sort.
        KeyedList {
            id: table
            Layout.fillWidth: true
            Layout.fillHeight: true
            visible: library.tracks.count > 0
            model: library.tracks
            name: qsTr("Tracks")
            onChosen: index => playback.playShownTracks(index, 0)
            onMenuAsked: (index, over) => {
                const id = over.trackId, album = over.albumId
                const deeds = [{ text: qsTr("Play from here"), act: () => playback.playShownTracks(index, 0) },
                               { text: qsTr("Play next"), act: () => playback.queueTrack(id, true) },
                               { text: qsTr("Add to the queue"), act: () => playback.queueTrack(id, false) },
                               { text: qsTr("Add to a playlist…"), act: () => ApplicationWindow.window.choosePlaylist([id], 0, false) }]
                if (album > 0) deeds.push({ text: qsTr("Open the album"), act: () => page.albumOpened(album) })
                offer(deeds, over)
            }
            onOtherKey: event => {
                if (event.modifiers !== Qt.NoModifier || !currentItem) return
                if (event.key >= Qt.Key_0 && event.key <= Qt.Key_5) {
                    library.rate(currentItem.trackId, (event.key - Qt.Key_0) * 2)
                    event.accepted = true
                }
            }
            clip: true
            boundsBehavior: Flickable.StopAtBounds
            ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }
            // The headings stay in view while the table scrolls.
            headerPositioning: ListView.OverlayHeader

            readonly property int gap: 14
            readonly property int yearWidth: width > 760 ? 46 : 0
            readonly property int lengthWidth: 52
            readonly property int kindWidth: width > 980 ? 104 : 0
            readonly property int ratingWidth: 70
            readonly property int playsWidth: width > 1180 ? 46 : 0
            readonly property int addedWidth: width > 1180 ? 86 : 0
            readonly property int fixed: yearWidth + lengthWidth + kindWidth + ratingWidth + playsWidth + addedWidth
            readonly property int shownColumns: 4 + (yearWidth > 0) + (kindWidth > 0) + (playsWidth > 0) + (addedWidth > 0)
            readonly property real rest: width - 24 - fixed - (shownColumns + 2) * gap
            readonly property real titleWidth: Math.max(90, rest * 0.38)
            readonly property real artistWidth: Math.max(70, rest * 0.30)
            readonly property real albumWidth: Math.max(70, rest * 0.32)

            header: Rectangle {
                z: 2
                width: table.width
                height: 32
                color: Theme.night
                Row {
                    x: 12
                    spacing: table.gap
                    anchors.verticalCenter: parent.verticalCenter
                    SortHeading { width: table.titleWidth; text: qsTr("Title"); key: "title"; sortedBy: page.sortedBy; down: page.down; onAsked: key => bar.sortBy(key) }
                    SortHeading { width: table.artistWidth; text: qsTr("Artist"); key: "artist"; sortedBy: page.sortedBy; down: page.down; onAsked: key => bar.sortBy(key) }
                    SortHeading { width: table.albumWidth; text: qsTr("Album"); key: "album"; sortedBy: page.sortedBy; down: page.down; onAsked: key => bar.sortBy(key) }
                    SortHeading { visible: table.yearWidth > 0; width: table.yearWidth; text: qsTr("Year"); key: "year"; atEnd: true; sortedBy: page.sortedBy; down: page.down; onAsked: key => bar.sortBy(key) }
                    SortHeading { width: table.lengthWidth; text: qsTr("Time"); key: "length"; atEnd: true; sortedBy: page.sortedBy; down: page.down; onAsked: key => bar.sortBy(key) }
                    SortHeading { visible: table.kindWidth > 0; width: table.kindWidth; text: qsTr("Kind"); key: "format"; sortedBy: page.sortedBy; down: page.down; onAsked: key => bar.sortBy(key) }
                    SortHeading { width: table.ratingWidth; text: qsTr("Rating"); key: "rating"; sortedBy: page.sortedBy; down: page.down; onAsked: key => bar.sortBy(key) }
                    SortHeading { visible: table.playsWidth > 0; width: table.playsWidth; text: qsTr("Plays"); key: "plays"; atEnd: true; sortedBy: page.sortedBy; down: page.down; onAsked: key => bar.sortBy(key) }
                    SortHeading { visible: table.addedWidth > 0; width: table.addedWidth; text: qsTr("Added"); key: "added"; atEnd: true; sortedBy: page.sortedBy; down: page.down; onAsked: key => bar.sortBy(key) }
                }
                Rectangle { anchors.bottom: parent.bottom; width: parent.width; height: 1; color: Theme.line }
            }

            delegate: Rectangle {
                id: line
                required property int index
                required property var trackId
                required property var albumId
                required property string title
                required property string artist
                required property string album
                required property double seconds
                required property string format
                required property int rating
                required property int year
                required property int plays
                required property var added
                readonly property bool heard: playback.playing && line.trackId === playback.trackId
                width: table.width
                height: 34
                color: over.hovered ? Theme.raised : "transparent"
                Accessible.role: Accessible.ListItem
                Accessible.name: [line.title].concat([line.artist, line.album].filter(s => s.length > 0)).concat(line.year > 0 ? [line.year] : [])
                                 .concat([library.timeText(line.seconds)]).concat(line.rating > 0 ? [qsTr("rated %1 of 5").arg(line.rating / 2)] : [])
                                 .concat(line.heard ? [qsTr("playing")] : []).join(", ")
                Accessible.focusable: true
                Accessible.selected: ListView.isCurrentItem
                Accessible.onPressAction: playback.playShownTracks(line.index, 0)
                Ring { shown: line.ListView.isCurrentItem && table.keysHere }
                HoverHandler { id: over }
                TapHandler { acceptedButtons: Qt.RightButton; onTapped: table.rightClickedAt(line.index, line) }
                Rectangle { visible: line.heard; width: 3; height: parent.height; color: Theme.signal }
                // To play the list from here.
                // keys: Enter, the list's
                MouseArea {
                    anchors.fill: parent
                    onClicked: table.clickedAt(line.index)
                    onDoubleClicked: playback.playShownTracks(line.index, 0)
                }
                Row {
                    x: 12
                    height: parent.height
                    spacing: table.gap
                    Text {
                        textFormat: Text.PlainText
                        anchors.verticalCenter: parent.verticalCenter
                        width: table.titleWidth
                        text: line.title
                        color: line.heard ? Theme.signal : Theme.paper
                        font.pixelSize: Theme.normal
                        elide: Text.ElideRight
                    }
                    Text {
                        textFormat: Text.PlainText
                        anchors.verticalCenter: parent.verticalCenter
                        width: table.artistWidth
                        text: line.artist
                        color: Theme.dim
                        font.pixelSize: Theme.normal
                        elide: Text.ElideRight
                    }
                    Text {
                        textFormat: Text.PlainText
                        anchors.verticalCenter: parent.verticalCenter
                        width: table.albumWidth
                        text: line.album
                        color: albumArea.containsMouse ? Theme.paper : Theme.dim
                        font.pixelSize: Theme.normal
                        font.underline: albumArea.containsMouse
                        elide: Text.ElideRight
                        // keys: the row's menu ("Open the album")
                        MouseArea {
                            id: albumArea
                            width: Math.min(parent.implicitWidth, parent.width)
                            height: parent.height
                            enabled: line.albumId > 0
                            hoverEnabled: true
                            cursorShape: Qt.PointingHandCursor
                            onClicked: page.albumOpened(line.albumId)
                        }
                    }
                    Label2 {
                        anchors.verticalCenter: parent.verticalCenter
                        visible: table.yearWidth > 0
                        width: table.yearWidth
                        horizontalAlignment: Text.AlignRight
                        text: line.year > 0 ? line.year : ""
                        font.pixelSize: Theme.normal
                    }
                    Label2 {
                        anchors.verticalCenter: parent.verticalCenter
                        width: table.lengthWidth
                        horizontalAlignment: Text.AlignRight
                        text: library.timeText(line.seconds)
                        font.pixelSize: Theme.normal
                    }
                    Label2 {
                        anchors.verticalCenter: parent.verticalCenter
                        visible: table.kindWidth > 0
                        width: table.kindWidth
                        text: line.format
                    }
                    Item {
                        anchors.verticalCenter: parent.verticalCenter
                        width: table.ratingWidth
                        height: 16
                        Rating {
                            keyed: false
                            Accessible.ignored: true
                            anchors.verticalCenter: parent.verticalCenter
                            opacity: line.rating > 0 || over.hovered ? 1 : 0
                            value: line.rating
                            onRated: value => library.rate(line.trackId, value)
                        }
                    }
                    Label2 {
                        anchors.verticalCenter: parent.verticalCenter
                        visible: table.playsWidth > 0
                        width: table.playsWidth
                        horizontalAlignment: Text.AlignRight
                        text: line.plays > 0 ? line.plays : ""
                        font.pixelSize: Theme.normal
                    }
                    Label2 {
                        anchors.verticalCenter: parent.verticalCenter
                        visible: table.addedWidth > 0
                        width: table.addedWidth
                        horizontalAlignment: Text.AlignRight
                        text: line.added > 0 ? Qt.formatDate(new Date(line.added * 1000), "yyyy-MM-dd") : ""
                    }
                }
                // Under the pointer: into a playlist, next, to the queue's end (over the last columns).
                Rectangle {
                    visible: over.hovered
                    anchors.right: parent.right
                    height: parent.height
                    width: deeds.implicitWidth + 32
                    color: Theme.raised
                    Row {
                        id: deeds
                        anchors.centerIn: parent
                        spacing: 16
                        Repeater {
                            model: [{ word: qsTr("+ playlist"), deed: 0 }, { word: qsTr("next"), deed: 1 }, { word: qsTr("+ queue"), deed: 2 }]
                            Label2 {
                                required property var modelData
                                text: modelData.word
                                caps: true
                                color: deedArea.containsMouse ? Theme.signal : Theme.dim
                                // keys: the row's menu
                                MouseArea {
                                    id: deedArea
                                    anchors.fill: parent
                                    anchors.margins: -6
                                    hoverEnabled: true
                                    cursorShape: Qt.PointingHandCursor
                                    onClicked: {
                                        if (parent.modelData.deed === 0) ApplicationWindow.window.choosePlaylist([line.trackId], 0, false)
                                        else playback.queueTrack(line.trackId, parent.modelData.deed === 1)
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
        Item {
            visible: library.tracks.count === 0
            Layout.fillWidth: true
            Layout.fillHeight: true
            Column {
                anchors.centerIn: parent
                spacing: 14
                Label2 {
                    anchors.horizontalCenter: parent.horizontalCenter
                    text: library.empty ? qsTr("Nothing in the library yet") : qsTr("No track matches these choices")
                    font.pixelSize: Theme.large
                    font.weight: Font.Light
                }
                TextButton {
                    anchors.horizontalCenter: parent.horizontalCenter
                    visible: bar.narrowed
                    text: qsTr("Show all")
                    onClicked: bar.clear()
                }
            }
        }
    }
}
