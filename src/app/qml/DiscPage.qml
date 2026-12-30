// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts

// The audio CD in the drive: its picture and names (from MusicBrainz, which is asked as soon as
// the disc comes in, or from the disc itself), and its tracks.
Item {
    id: page
    readonly property string heading: qsTr("CD")
    readonly property bool ofDisc: true          // the window takes the colour of the disc's picture (Main.qml)
    // The picture as large as the page allows, within reason: as an album's (AlbumPage.qml).
    readonly property int side: Math.round(Math.max(308, Math.min(420, (page.width - 2 * Theme.edge) * 0.3)))
    // The song of this disc that is heard, or waits to go on, is in view when the page opens, and the keys are on it.
    Component.onCompleted: if (discs.present && playback.discId === discs.discId && playback.discTrack >= 0) Qt.callLater(() => {
        list.currentIndex = playback.discTrack
        list.forceLayout()
        list.positionViewAtIndex(playback.discTrack, ListView.Contain)
    })

    // No disc: why, in a sentence.
    Column {
        visible: !discs.present
        anchors.centerIn: parent
        spacing: 12
        width: Math.min(parent.width - 80, 560)
        Label2 {
            width: parent.width
            horizontalAlignment: Text.AlignHCenter
            text: !discs.supported ? qsTr("Arietta was built without libcdio, which reads audio CDs.") : discs.state !== "" ? discs.state : qsTr("No CD in the drive.")
            font.pixelSize: Theme.large
            font.weight: Font.Light
            wrapMode: Text.Wrap
        }
    }

    readonly property bool shortPage: height < 550
    RowLayout {
        visible: discs.present
        anchors.fill: parent
        anchors.margins: Theme.edge
        anchors.topMargin: page.shortPage ? 14 : Theme.edge
        anchors.bottomMargin: anchors.topMargin
        spacing: 14                        // (and the room of the scroll bar beside the column)

        // The column scrolls where it is higher than the page: what names the disc stands at its
        // end, and lay under the player's bar.
        Flickable {
            id: side
            Layout.fillHeight: true
            Layout.preferredWidth: page.side + 14
            Layout.maximumWidth: page.side + 14
            contentHeight: about.implicitHeight
            clip: contentHeight > height     // (or the ring of the keys is cut at its left)
            boundsBehavior: Flickable.StopAtBounds
            ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

            ColumnLayout {
                id: about
                width: page.side
                spacing: page.shortPage ? 5 : 10
                Cover {
                    // As large as leaves playing and ripping in view, and what names the disc as far as it can.
                    readonly property real room: side.height - about.spacing - deeds.implicitHeight
                    readonly property int size: Math.max(80, Math.min(page.side, Math.max(room - about.spacing - named.implicitHeight, Math.min(150, room))))
                    Layout.preferredWidth: size
                    Layout.preferredHeight: size
                    source: discs.picture
                    name: discs.title !== "" ? discs.title : "CD"
                }
                ColumnLayout {
                    id: deeds
                    Layout.fillWidth: true
                    spacing: about.spacing
                    Text {
                        textFormat: Text.PlainText
                        Layout.fillWidth: true
                        Layout.topMargin: 8
                        text: discs.title !== "" ? discs.title : qsTr("Audio CD")
                        color: Theme.paper
                        font.pixelSize: page.shortPage ? Theme.large : text.length > 40 ? Theme.large : 28
                        font.weight: Font.Bold
                        lineHeight: 1.05
                        wrapMode: Text.Wrap
                        maximumLineCount: page.shortPage ? 2 : 3
                        elide: Text.ElideRight
                    }
                    Text {
                        textFormat: Text.PlainText
                        Layout.fillWidth: true
                        visible: discs.artist !== ""
                        text: discs.artist
                        color: Theme.paper
                        font.pixelSize: page.shortPage ? Theme.normal + 1 : Theme.normal + 3
                        elide: Text.ElideRight
                    }
                    Label2 {
                        Layout.fillWidth: true
                        wrapMode: Text.Wrap
                        text: {
                            const parts = []
                            if (discs.year !== "") parts.push(discs.year)
                            parts.push(qsTr("%n track(s)", "", discs.tracks.length))
                            parts.push(library.timeText(discs.seconds))
                            return parts.join("  ·  ")
                        }
                    }
                    Label2 {
                        Layout.fillWidth: true
                        text: qsTr("CD  ·  16 bits, 44.1 kHz")
                        color: Theme.paper
                    }
                    // (Wrapped where the words of a language are longer: a row held the whole column wider
                    // than it is shown, and its right side was cut off.)
                    Flow {
                        Layout.fillWidth: true
                        Layout.topMargin: page.shortPage ? 4 : 10
                        spacing: 8
                        TextButton { text: qsTr("Play"); strong: true; enabledNow: !discs.ripping; onClicked: discs.play(0) }
                        TextButton { text: qsTr("Next"); enabledNow: !discs.ripping; onClicked: { discs.queue(true); said(qsTr("is next")) } }
                        TextButton { text: qsTr("Queue"); enabledNow: !discs.ripping; onClicked: { discs.queue(false); said(qsTr("added")) } }
                    }
                    Flow {
                        Layout.fillWidth: true
                        spacing: 8
                        TextButton { text: discs.ripping ? qsTr("Being ripped") : qsTr("Rip"); lit: discs.ripping; onClicked: ApplicationWindow.window.openRip() }
                        TextButton { text: qsTr("Eject"); enabledNow: !discs.ripping; onClicked: discs.eject() }
                    }
                }
                ColumnLayout {
                    id: named
                    Layout.fillWidth: true
                    spacing: about.spacing
                    // Where the names are from, and what the lookup is doing or found.
                    Label2 {
                        Layout.fillWidth: true
                        Layout.topMargin: 14
                        wrapMode: Text.Wrap
                        text: discs.namesFrom === "MusicBrainz" ? qsTr("Names from MusicBrainz")
                              : discs.namesFrom === "the disc" ? qsTr("Names from the disc itself")
                              : discs.namesFrom === "you" ? qsTr("Names you typed")
                              : discs.lookingUp ? "" : qsTr("No names for this disc")
                        color: Theme.paper
                    }
                    Label2 {
                        Layout.fillWidth: true
                        visible: text !== ""
                        wrapMode: Text.Wrap
                        text: discs.said
                        color: discs.lookupFailed ? Theme.signal : Theme.dim
                    }
                    // Pressings of the same disc in several editions: which one this is. Or, where MusicBrainz
                    // does not know the disc, albums of as many tracks of about the same lengths, which may be
                    // anything: nothing of those is taken until one is chosen. "None of these" is always there.
                    Choice {
                        id: editionChoice
                        readonly property bool guesses: discs.editions.length > 0 && !discs.editions[0].thisDisc
                        readonly property string chosenId: {
                            for (const e of discs.editions) if (e.chosen) return e.id
                            return ""
                        }
                        name: guesses ? qsTr("Album") : qsTr("Edition")
                        visible: discs.editions.length > 1 || discs.editions.length === 1 && chosenId === ""
                        Layout.fillWidth: true
                        lights: false
                        menuWidth: 520                   // (wider than its button: which album, from when and by whom)
                        value: chosenId
                        options: (chosenId === "" ? [{ value: "", text: qsTr("Is it one of these?") }] : [])
                                 .concat(discs.editions.map(e => guesses
                                     ? { value: e.id, text: e.artist !== "" ? qsTr("%1 by %2").arg(e.title).arg(e.artist) : e.title,
                                         note: [e.line, e.words].filter(w => w !== "").join("  ·  ") }
                                     : { value: e.id, text: e.line !== "" ? e.line : e.title }))
                                 .concat([{ value: "none", text: qsTr("None of these") }])
                        onChosen: value => { if (value !== "") discs.choose(value) }
                    }
                    Flow {
                        Layout.fillWidth: true
                        spacing: 10
                        TextButton {
                            visible: !discs.lookingUp && discs.namesFrom !== "MusicBrainz" && discs.editions.length === 0 || discs.lookupFailed
                            text: qsTr("Look it up again")
                            onClicked: discs.lookUp()
                        }
                        // Names that are not this disc's, also those kept from an earlier time.
                        TextButton {
                            visible: !discs.lookingUp && discs.namesFrom === "MusicBrainz" && !discs.ripping
                            text: qsTr("Not this album")
                            onClicked: discs.otherNames()
                        }
                        TextButton {
                            visible: !discs.ripping
                            text: discs.namesFrom === "" ? qsTr("Type the names") : qsTr("Change the names")
                            onClicked: ApplicationWindow.window.openDiscNames()
                        }
                    }
                }
            }
        }

        // From the keyboard (KeyedList.qml): Enter plays from a track, the menu key queues it.
        KeyedList {
            id: list
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.rightMargin: -12          // (its rows have that much of their own)
            clip: true
            boundsBehavior: Flickable.StopAtBounds
            ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }
            model: discs.tracks
            name: qsTr("Tracks of the disc")
            onChosen: index => discs.play(index)
            onMenuAsked: (index, over) => offer([{ text: qsTr("Play from here"), act: () => discs.play(index) },
                                                 { text: qsTr("Play next"), act: () => discs.queueTrack(index, true) },
                                                 { text: qsTr("Add to the queue"), act: () => discs.queueTrack(index, false) }], over)
            delegate: Rectangle {
                id: row
                required property var modelData
                required property int index
                readonly property bool heard: playback.playing && discs.heard === row.index
                width: list.width
                height: Theme.compact ? 38 : 44
                color: over.hovered ? Theme.raised : "transparent"
                Behavior on color { ColorAnimation { duration: 90 } }
                Accessible.role: Accessible.ListItem
                Accessible.name: row.modelData.number + ". " + [row.modelData.title].concat(row.modelData.artist !== "" && row.modelData.artist !== discs.artist ? [row.modelData.artist] : [])
                                 .concat([library.timeText(row.modelData.seconds)]).concat(row.heard ? [qsTr("playing")] : []).join(", ")
                Accessible.focusable: true
                Accessible.selected: ListView.isCurrentItem
                Accessible.onPressAction: discs.play(row.index)
                Ring { shown: row.ListView.isCurrentItem && list.keysHere }
                HoverHandler { id: over }
                TapHandler { acceptedButtons: Qt.RightButton; onTapped: list.rightClickedAt(row.index, row) }
                Rectangle { visible: row.heard; width: 3; height: parent.height; color: Theme.signal }
                // keys: Enter, the list's
                MouseArea {
                    anchors.fill: parent
                    anchors.rightMargin: deeds.visible ? deeds.width + 16 : 0
                    onClicked: list.clickedAt(row.index)
                    onDoubleClicked: discs.play(row.index)
                }
                Label2 {
                    id: number
                    x: 12
                    width: 30
                    anchors.verticalCenter: parent.verticalCenter
                    text: row.modelData.number
                    horizontalAlignment: Text.AlignRight
                    font.pixelSize: Theme.normal
                }
                Text {
                    anchors.left: number.right
                    anchors.leftMargin: 16
                    anchors.right: length.left
                    anchors.rightMargin: 16
                    anchors.verticalCenter: parent.verticalCenter
                    textFormat: Text.StyledText
                    elide: Text.ElideRight
                    color: row.heard ? Theme.signal : Theme.paper
                    font.pixelSize: Theme.normal
                    // The artist only where it is not the album's, as in an album's list.
                    text: {
                        const plain = words => words.replace(/&/g, "&amp;").replace(/</g, "&lt;")
                        const own = row.modelData.artist !== discs.artist ? row.modelData.artist : ""
                        return plain(row.modelData.title) + (own !== "" ? "  <font color=\"" + Theme.dim + "\">" + plain(own) + "</font>" : "")
                    }
                }
                Label2 {
                    id: length
                    anchors.right: parent.right
                    anchors.rightMargin: 16
                    anchors.verticalCenter: parent.verticalCenter
                    text: library.timeText(row.modelData.seconds)
                    font.pixelSize: Theme.normal
                }
                // Under the pointer: next, or to the queue's end (over the length).
                Rectangle {
                    id: deeds
                    visible: over.hovered
                    anchors.right: parent.right
                    height: parent.height
                    width: words.implicitWidth + 32
                    color: Theme.raised
                    Row {
                        id: words
                        anchors.centerIn: parent
                        spacing: 16
                        Repeater {
                            model: [{ word: qsTr("next"), next: true }, { word: qsTr("+ queue"), next: false }]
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
                                    onClicked: discs.queueTrack(row.index, parent.modelData.next)
                                }
                            }
                        }
                    }
                }
            }
        }
    }
}
