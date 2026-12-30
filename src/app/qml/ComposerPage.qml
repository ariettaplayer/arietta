// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls.Basic

// A composer's works (library.h: works_of), each with its recordings: the tracks of one album that
// are part of it, in the order of their movements. Enter or a double click plays a recording;
// the menu key offers the rest.
Item {
    id: page
    signal albumOpened(var albumId)
    required property var composerKey
    // (The store has one composer's works at a time: another's page may have been open over this one.)
    StackView.onActivated: library.showComposer(composerKey)
    readonly property string heading: library.composerName

    Label2 {
        anchors.centerIn: parent
        visible: list.count === 0
        text: qsTr("Nothing of this composer's is in the library now.")
    }

    KeyedList {
        id: list
        anchors.fill: parent
        anchors.margins: Theme.edge - 12
        model: library.composerWorks
        name: qsTr("Works and their recordings")
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }
        section.property: "work"
        section.criteria: ViewSection.FullString
        section.delegate: Label2 {
            required property string section
            width: list.width
            text: section.length > 0 ? section : qsTr("Pieces that name no work")
            caps: section.length === 0
            color: Theme.signal
            font.pixelSize: section.length > 0 ? Theme.normal + 2 : Theme.small
            wrapMode: Text.Wrap
            topPadding: 22
            bottomPadding: 6
            leftPadding: 12
        }
        onChosen: index => playback.playTracks(currentItem.tracks)
        onMenuAsked: (index, over) => {
            const r = over
            list.offer([{ text: qsTr("Play"), act: () => playback.playTracks(r.tracks) },
                        { text: qsTr("Play next"), act: () => playback.queueTracks(r.tracks, true) },
                        { text: qsTr("Add to the queue"), act: () => playback.queueTracks(r.tracks, false) },
                        { text: qsTr("Open the album"), act: () => page.albumOpened(r.albumId) }], over.line)
        }

        delegate: Item {
            id: row
            required property int index
            required property string work
            required property var albumId
            required property string albumTitle
            required property string performers
            required property int year
            required property var tracks
            required property int count
            required property double seconds
            readonly property alias line: line
            width: list.width
            height: 40
            Accessible.role: Accessible.ListItem
            Accessible.name: {
                const words = [row.albumTitle]
                if (row.performers.length > 0) words.push(row.performers)
                if (row.year > 0) words.push(row.year)
                words.push(qsTr("%n track(s)", "", row.count))
                words.push(library.timeText(row.seconds))
                return words.join(", ")
            }
            Accessible.focusable: true
            Accessible.selected: ListView.isCurrentItem
            Accessible.onPressAction: playback.playTracks(row.tracks)
            Rectangle {
                id: line
                anchors.fill: parent
                color: over.hovered ? Theme.raised : "transparent"
                Ring { shown: row.ListView.isCurrentItem && list.keysHere }
                Text {
                    anchors.left: parent.left
                    anchors.leftMargin: 24
                    anchors.right: tail.left
                    anchors.rightMargin: 16
                    anchors.verticalCenter: parent.verticalCenter
                    textFormat: Text.StyledText
                    elide: Text.ElideRight
                    color: Theme.paper
                    font.pixelSize: Theme.normal
                    text: {
                        const plain = s => s.replace(/&/g, "&amp;").replace(/</g, "&lt;")
                        const other = []
                        if (row.performers.length > 0) other.push(row.performers)
                        if (row.year > 0) other.push(String(row.year))
                        return plain(row.albumTitle) + (other.length > 0 ? "  <font color=\"" + Theme.dim + "\">" + plain(other.join("  ·  ")) + "</font>" : "")
                    }
                }
                Row {
                    id: tail
                    anchors.right: parent.right
                    anchors.rightMargin: 16
                    anchors.verticalCenter: parent.verticalCenter
                    spacing: 16
                    Label2 {
                        visible: over.hovered
                        text: qsTr("next")
                        caps: true
                        color: nextArea.containsMouse ? Theme.signal : Theme.dim
                        // keys: the row's menu
                        MouseArea {
                            id: nextArea
                            anchors.fill: parent
                            anchors.margins: -6
                            hoverEnabled: true
                            onClicked: playback.queueTracks(row.tracks, true)
                        }
                    }
                    Label2 {
                        visible: over.hovered
                        text: qsTr("+ queue")
                        caps: true
                        color: queueArea.containsMouse ? Theme.signal : Theme.dim
                        // keys: the row's menu
                        MouseArea {
                            id: queueArea
                            anchors.fill: parent
                            anchors.margins: -6
                            hoverEnabled: true
                            onClicked: playback.queueTracks(row.tracks, false)
                        }
                    }
                    Label2 { text: qsTr("%n track(s)", "", row.count) }
                    Label2 {
                        text: library.timeText(row.seconds)
                        width: 52
                        horizontalAlignment: Text.AlignRight
                        font.pixelSize: Theme.normal
                    }
                }
                // keys: Enter plays (the list's); the menu key offers the rest
                MouseArea {
                    anchors.left: parent.left
                    anchors.right: tail.left
                    height: parent.height
                    onClicked: list.clickedAt(row.index)
                    onDoubleClicked: playback.playTracks(row.tracks)
                }
                HoverHandler { id: over }
                TapHandler { acceptedButtons: Qt.RightButton; onTapped: list.rightClickedAt(row.index, row) }
            }
        }
    }
}
