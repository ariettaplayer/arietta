// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Dialogs

// The playlists: to open, play, make, and take in from files; the listener's own, then those
// found in the music folders.
Item {
    id: page
    signal playlistOpened(var playlistId)
    signal ruleAsked()                 // a playlist that keeps itself is to be made
    readonly property string heading: qsTr("Playlists")

    FileDialog {
        id: importer
        title: qsTr("A playlist file")
        nameFilters: [qsTr("Playlists (*.m3u *.m3u8 *.pls *.xspf)"), qsTr("All files (*)")]
        onAccepted: {
            const made = library.importPlaylist(selectedFile)
            if (made) page.playlistOpened(made)
        }
    }
    function make() {
        if (name.text.trim().length === 0) return
        const made = library.newPlaylist(name.text)
        name.text = ""
        if (made) page.playlistOpened(made)
    }

    Flow {
        id: tools
        x: Theme.edge
        y: 16
        width: parent.width - 2 * Theme.edge
        spacing: 8
        Field {
            id: name
            hint: qsTr("A new playlist")
            onAccepted: page.make()
        }
        TextButton { text: qsTr("Make"); onClicked: page.make() }
        TextButton { text: qsTr("Take in a file"); onClicked: importer.open() }
        TextButton { text: qsTr("One that keeps itself"); onClicked: page.ruleAsked() }
    }
    Label2 {
        anchors.horizontalCenter: parent.horizontalCenter
        y: Math.max(tools.y + tools.height + 20, (parent.height - height) / 2)
        width: parent.width - 80
        visible: library.playlists.count === 0
        horizontalAlignment: Text.AlignHCenter
        wrapMode: Text.Wrap
        text: qsTr("No playlists yet.\nMake one here, put tracks or an album into one from where they are shown, take in a playlist file,\nor make one that keeps itself by a rule (\"rated four or more\", \"new this month\").\nPlaylist files in the music folders appear here by themselves.")
        font.pixelSize: Theme.normal + 2
        lineHeight: 1.4
    }
    KeyedList {
        id: list
        anchors.fill: parent
        anchors.margins: Theme.edge - 12
        anchors.topMargin: tools.y + tools.height + 16
        model: library.playlists
        name: qsTr("Playlists")
        onChosen: index => page.playlistOpened(currentItem.playlistId)
        onMenuAsked: (index, over) => {
            const id = over.playlistId
            const open = [{ text: qsTr("Open"), act: () => page.playlistOpened(id) }]
            offer(over.entries === 0 ? open : open.concat([{ text: qsTr("Play"), act: () => playback.playPlaylist(id, 0) },
                                                           { text: qsTr("Play next"), act: () => playback.queuePlaylist(id, true) },
                                                           { text: qsTr("Add to the queue"), act: () => playback.queuePlaylist(id, false) }]), over)
        }
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }
        section.property: "found"
        section.delegate: Item {
            required property string section
            width: list.width
            height: section === "true" ? 52 : 0
            Label2 {
                visible: parent.section === "true"
                x: 12
                anchors.bottom: parent.bottom
                anchors.bottomMargin: 8
                text: qsTr("Found in the music folders")
                caps: true
                color: Theme.dim
            }
        }
        delegate: Rectangle {
            id: row
            required property var playlistId
            required property string name
            required property int entries
            required property double seconds
            required property bool smart
            required property bool found
            required property string file
            required property int index
            width: list.width
            height: 44
            color: over.hovered ? Theme.raised : "transparent"
            Accessible.role: Accessible.ListItem
            Accessible.name: [row.name].concat(row.smart ? [qsTr("keeps itself")] : []).concat(row.found ? [qsTr("the file %1").arg(row.file)] : [])
                             .concat([qsTr("%n track(s)", "", row.entries), library.timeText(row.seconds)]).join(", ")
            Accessible.focusable: true
            Accessible.selected: ListView.isCurrentItem
            Accessible.onPressAction: page.playlistOpened(row.playlistId)
            Ring { shown: row.ListView.isCurrentItem && list.keysHere }
            Text {
                textFormat: Text.PlainText
                id: title
                x: 12
                anchors.verticalCenter: parent.verticalCenter
                width: Math.min(implicitWidth, parent.width - 500)
                text: row.name
                color: Theme.paper
                font.pixelSize: Theme.normal + 1
                elide: Text.ElideRight
            }
            Label2 {
                anchors.left: title.right
                anchors.leftMargin: 14
                anchors.verticalCenter: parent.verticalCenter
                width: Math.min(implicitWidth, row.width - title.width - 520)
                visible: row.smart || row.found
                text: row.found ? row.file : qsTr("keeps itself")
                color: Theme.faint
                elide: Text.ElideMiddle
            }
            // keys: Enter, the list's
            MouseArea { anchors.fill: parent; cursorShape: Qt.PointingHandCursor; onClicked: { list.clickedAt(row.index); page.playlistOpened(row.playlistId) } }
            TapHandler { acceptedButtons: Qt.RightButton; onTapped: list.rightClickedAt(row.index, row) }
            Row {
                anchors.right: parent.right
                anchors.rightMargin: 18
                anchors.verticalCenter: parent.verticalCenter
                spacing: 16
                Repeater {
                    model: [{ word: qsTr("play"), what: 0 }, { word: qsTr("next"), what: 1 }, { word: qsTr("queue"), what: 2 }]
                    Label2 {
                        required property var modelData
                        visible: over.hovered && row.entries > 0
                        text: modelData.word
                        caps: true
                        color: wordArea.containsMouse ? Theme.signal : Theme.dim
                        // keys: the row's menu
                        MouseArea {
                            id: wordArea
                            anchors.fill: parent
                            anchors.margins: -6
                            hoverEnabled: true
                            onClicked: modelData.what === 0 ? playback.playPlaylist(row.playlistId, 0) : playback.queuePlaylist(row.playlistId, modelData.what === 1)
                        }
                    }
                }
                Label2 {
                    width: 150
                    horizontalAlignment: Text.AlignRight
                    text: qsTr("%n track(s)", "", row.entries) + "  ·  " + library.timeText(row.seconds)
                }
            }
            HoverHandler { id: over }
        }
    }
}
