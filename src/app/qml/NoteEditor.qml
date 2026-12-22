// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls.Basic

// The listener's own words on a track or an album, kept in the library and nowhere else (the
// files are left as they are). Enter makes a new line; Ctrl+Enter keeps, Escape leaves it as it was.
Popup {
    id: editor
    property string kind: "track"      // "track" or "album"
    property var itemId: 0
    property string itemName: ""
    property string before: ""

    function ask(aKind, anId, aName) {
        kind = aKind
        itemId = anId
        itemName = aName
        before = kind === "album" ? library.albumNote(anId) : library.trackNote(anId)
        words.text = before
        open()
    }
    function keep() {
        if (kind === "album") library.setAlbumNote(itemId, words.text)
        else library.setTrackNote(itemId, words.text)
        close()
    }

    modal: true
    focus: true
    anchors.centerIn: Overlay.overlay
    width: Math.min(560, (Overlay.overlay ? Overlay.overlay.width : 600) - 40)
    padding: 18
    background: Rectangle { color: Theme.panel; border.color: Theme.line }
    Overlay.modal: Rectangle { color: "#99000000" }

    contentItem: Column {
        spacing: 12
        Label2 {
            width: parent.width
            text: editor.kind === "album" ? qsTr("A note on the album") : qsTr("A note on the track")
            caps: true
            color: Theme.signal
        }
        Text {
            textFormat: Text.PlainText
            width: parent.width
            text: editor.itemName
            color: Theme.paper
            font.pixelSize: Theme.normal + 1
            elide: Text.ElideRight
        }
        Rectangle {
            width: parent.width
            height: 160
            color: Theme.night
            border.color: words.activeFocus ? Theme.signal : Theme.line
            HoverHandler { cursorShape: Qt.IBeamCursor }
            TapHandler { onTapped: words.forceActiveFocus() }
            Flickable {
                id: scroller
                anchors.fill: parent
                anchors.margins: 11
                clip: true
                contentHeight: words.implicitHeight
                boundsBehavior: Flickable.StopAtBounds
                ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }
                function show(r) {
                    if (r.y < contentY) contentY = r.y
                    else if (r.y + r.height > contentY + height) contentY = r.y + r.height - height
                }
                TextEdit {
                    id: words
                    objectName: "noteWords"
                    textFormat: TextEdit.PlainText
                    width: scroller.width
                    Accessible.name: editor.kind === "album" ? qsTr("Your note on the album") : qsTr("Your note on the track")
                    activeFocusOnTab: true
                    Keys.onTabPressed: event => { nextItemInFocusChain(true).forceActiveFocus(Qt.TabFocusReason); event.accepted = true }
                    Keys.onBacktabPressed: event => { nextItemInFocusChain(false).forceActiveFocus(Qt.BacktabFocusReason); event.accepted = true }
                    color: Theme.paper
                    selectionColor: Theme.signal
                    selectedTextColor: Theme.night
                    font.pixelSize: Theme.normal
                    wrapMode: TextEdit.Wrap
                    selectByMouse: true
                    onCursorRectangleChanged: scroller.show(cursorRectangle)
                    Keys.onPressed: event => {
                        if ((event.key === Qt.Key_Return || event.key === Qt.Key_Enter) && (event.modifiers & Qt.ControlModifier)) {
                            editor.keep()
                            event.accepted = true
                        } else {
                            noteEdit.keys(event)
                        }
                    }
                    EditMenu { id: noteEdit }
                    Label2 {
                        Accessible.ignored: true
                        visible: words.text.length === 0
                        width: parent.width
                        wrapMode: Text.Wrap
                        text: editor.kind === "album" ? qsTr("Where you got it, what to listen for, which pressing it is…") : qsTr("What you hear in it, a favourite moment, who plays the solo…")
                        font.pixelSize: Theme.normal
                        color: Theme.faint
                    }
                }
            }
        }
        Label2 {
            width: parent.width
            wrapMode: Text.Wrap
            text: qsTr("Kept in Arietta's library, not written into the files. Ctrl+Enter keeps it.")
        }
        Row {
            spacing: 8
            TextButton { text: qsTr("Keep"); strong: true; onClicked: editor.keep() }
            TextButton { text: qsTr("Cancel"); onClicked: editor.close() }
            TextButton {
                visible: editor.before.length > 0
                text: qsTr("Take the note away")
                onClicked: {
                    words.text = ""
                    editor.keep()
                }
            }
        }
    }
    onOpened: {
        words.forceActiveFocus()
        words.cursorPosition = words.text.length
    }
}
