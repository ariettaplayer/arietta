// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls.Basic

// The music as it lies on the disk: the folders of the library, to walk through and to play.
// From the keyboard: the folders inside are stops of Tab with Up and Down between them (Enter
// opens one, the menu key plays or queues it), and Down from the last goes on to the tracks.
Item {
    id: page
    readonly property string heading: qsTr("Folders")
    RowMenu { id: menu }
    property Repeater folderRows: null        // the folders inside (made in the list's header, which has a scope of its own)
    readonly property var here: library.folder
    Component.onCompleted: library.openFolder(here.key ?? "")

    readonly property bool narrow: width < 760         // the buttons in a line of their own, under the way
    readonly property bool canGoUp: (here.crumbs ?? []).length > 1
    function goUp(keyboard) { goToCrumb(here.crumbs.length - 2, keyboard) }
    function goToCrumb(index, keyboard) {
        const path = here.crumbs
        visit(path[index].key, keyboard, path[index + 1].key)
    }
    function visit(key, keyboard, child) {
        library.openFolder(key)
        ApplicationWindow.window.changedUnderTheClick()      // (a double click went on into the folder inside it)
        // The folder rows live in the header, so ListView does not scroll to them itself.
        Qt.callLater(() => {
            if (page.here.key !== key || !page.visible) return
            tracks.positionViewAtBeginning()
            let index = 0
            if (child) {
                for (let i = 0; i < library.folderFolders.count; ++i)
                    if (library.folderFolders.value(i, "key") === child) { index = i; break }
            }
            const row = page.folderRows ? page.folderRows.itemAt(index) : null
            if (row) {
                page.reveal(row)
                if (keyboard) row.press.forceActiveFocus(Qt.TabFocusReason)
            } else if (keyboard && tracks.count > 0) {
                tracks.currentIndex = 0
                tracks.forceActiveFocus(Qt.TabFocusReason)
            }
        })
    }
    function reveal(row) {
        const y = row.mapToItem(tracks, 0, 0).y
        if (y < 0) tracks.contentY += y
        else if (y + row.height > tracks.height) tracks.contentY += y + row.height - tracks.height
    }

    // The way down to this folder; every part of it is a way back up.
    Flow {
        id: way
        x: Theme.edge
        y: 16
        width: parent.width - 2 * Theme.edge - (page.narrow ? 0 : tools.width + 16)
        spacing: 6
        Repeater {
            model: page.here.crumbs ?? []
            Row {
                id: crumb
                required property var modelData
                required property int index
                readonly property bool last: index === (page.here.crumbs ?? []).length - 1
                spacing: 6
                Text {
                    textFormat: Text.PlainText
                    // (A library folder is its whole path: cut in the middle where it is longer than the line, or it
                    // went on under the buttons.)
                    width: Math.min(implicitWidth, way.width - 20)
                    elide: Text.ElideMiddle
                    text: crumb.modelData.name
                    color: crumb.last ? Theme.paper : crumbArea.containsMouse ? Theme.signal : Theme.dim
                    font.pixelSize: Theme.normal
                    Press {
                        id: crumbArea
                        anchors.margins: -4
                        enabled: !crumb.last
                        name: qsTr("Up to %1").arg(crumb.modelData.name)
                        onActivated: page.goToCrumb(crumb.index, activeFocus)
                    }
                }
                Text { textFormat: Text.PlainText; Accessible.ignored: true; visible: !crumb.last; text: "/"; color: Theme.faint; font.pixelSize: Theme.normal }
            }
        }
    }
    Row {
        id: tools
        anchors.right: parent.right
        anchors.rightMargin: 24
        y: page.narrow ? way.y + way.height + 10 : 10
        spacing: 8
        visible: !library.empty
        Field {
            id: words
            least: 156
            hint: qsTr("Filter this folder")
            clearable: true
            onTextChanged: soon.restart()
            Timer { id: soon; interval: 250; onTriggered: library.filterFolder(words.text) }
            // (Another folder begins without.)
            Connections {
                target: library
                property string of: page.here.key ?? ""
                function onFolderChanged() {
                    const now = library.folder.key ?? "", another = now !== of
                    of = now
                    if (!another) return
                    words.text = ""
                    soon.stop()                        // (what was typed for the one before does not follow into this one)
                }
            }
        }
        TextButton { text: qsTr("Play all in it"); onClicked: playback.playFolder(page.here.key, 0, true) }
        TextButton { text: qsTr("Queue"); onClicked: { playback.queueFolder(page.here.key, false, true); said(qsTr("added")) } }
    }
    Label2 {
        anchors.centerIn: parent
        visible: library.folderFolders.count === 0 && library.folderTracks.count === 0
        text: (page.here.words ?? "") !== "" ? qsTr("Nothing here has these words") : qsTr("Nothing here")
        font.pixelSize: Theme.large
        font.weight: Font.Light
    }
    TrackList {
        id: tracks
        anchors.fill: parent
        anchors.margins: Theme.edge - 12
        anchors.topMargin: Math.max(60, (page.narrow ? tools.y + tools.height : way.y + way.height) + 14)
        model: library.folderTracks
        above: () => page.folderRows?.itemAt(page.folderRows.count - 1)?.press ?? null
        onPlayed: row => playback.playFolder(page.here.key, library.folderPlace(row), false)
        onQueued: (trackId, next) => playback.queueTrack(trackId, next)
        onListed: trackId => ApplicationWindow.window.choosePlaylist([trackId], 0, false)
        // The folders inside come first, then the tracks that lie here themselves.
        header: Column {
            width: tracks.width
            Repeater {
                id: folderRows
                model: library.folderFolders
                Component.onCompleted: page.folderRows = folderRows
                Rectangle {
                    id: row
                    required property string key
                    required property string name
                    required property int index
                    readonly property alias press: press
                    function offerMenu() {
                        const key = row.key
                        menu.offer([{ text: qsTr("Open"), act: () => page.visit(key, true) },
                                    { text: qsTr("Play all in it"), act: () => playback.playFolder(key, 0, true) },
                                    { text: qsTr("Play next"), act: () => playback.queueFolder(key, true, true) },
                                    { text: qsTr("Add to the queue"), act: () => playback.queueFolder(key, false, true) },
                                    { text: qsTr("Add to a playlist…"), act: () => ApplicationWindow.window.choosePlaylist(library.folderTrackIds(key), 0, false) }], row)
                    }
                    width: tracks.width
                    height: 38
                    color: over.hovered ? Theme.raised : "transparent"
                    // A folder's mark: the tab of a folder, drawn with two bars.
                    Rectangle { x: 12; y: 13; width: 8; height: 2; color: Theme.dim }
                    Rectangle { x: 12; y: 17; width: 18; height: 9; color: "transparent"; border.color: Theme.dim; border.width: 1 }
                    Text {
                        textFormat: Text.PlainText
                        x: 52
                        width: parent.width - 260
                        anchors.verticalCenter: parent.verticalCenter
                        text: row.name
                        color: Theme.paper
                        font.pixelSize: Theme.normal
                        elide: Text.ElideMiddle
                    }
                    Press {
                        id: press
                        role: Accessible.ListItem
                        name: qsTr("Folder %1").arg(row.name)
                        hoverEnabled: false
                        offersMenu: true
                        onActiveFocusChanged: if (activeFocus) page.reveal(row)
                        onActivated: page.visit(row.key, activeFocus)
                        onMenuAsked: row.offerMenu()
                        Keys.onUpPressed: if (row.index > 0) folderRows.itemAt(row.index - 1).press.forceActiveFocus(Qt.BacktabFocusReason)
                        Keys.onDownPressed: {
                            if (row.index + 1 < folderRows.count) folderRows.itemAt(row.index + 1).press.forceActiveFocus(Qt.TabFocusReason)
                            else if (tracks.count > 0) {
                                // (The list is a scope: while a folder in it has its keys, the list's own rows never get them.)
                                press.focus = false
                                tracks.currentIndex = 0
                                tracks.forceActiveFocus(Qt.TabFocusReason)
                            }
                        }
                        // Left with Tab: coming round, the keys are the list's, not this folder's again.
                        Keys.onTabPressed: event => {
                            event.accepted = false
                            Qt.callLater(() => {
                                if (press.activeFocus || tracks.count === 0) return
                                press.focus = false
                                if (tracks.currentIndex < 0) tracks.currentIndex = 0
                                if (tracks.currentItem) tracks.currentItem.focus = true
                            })
                        }
                    }
                    Row {
                        anchors.right: parent.right
                        anchors.rightMargin: 16
                        anchors.verticalCenter: parent.verticalCenter
                        spacing: 16
                        Repeater {
                            model: [{ word: qsTr("play"), what: 0 }, { word: qsTr("next"), what: 1 }, { word: qsTr("queue"), what: 2 }]
                            Label2 {
                                required property var modelData
                                visible: over.hovered
                                text: modelData.word
                                caps: true
                                color: wordArea.containsMouse ? Theme.signal : Theme.dim
                                // keys: the folder's menu (the menu key)
                                MouseArea {
                                    id: wordArea
                                    anchors.fill: parent
                                    anchors.margins: -6
                                    hoverEnabled: true
                                    onClicked: modelData.what === 0 ? playback.playFolder(row.key, 0, true) : playback.queueFolder(row.key, modelData.what === 1, true)
                                }
                            }
                        }
                    }
                    HoverHandler { id: over }
                }
            }
        }
    }
}
