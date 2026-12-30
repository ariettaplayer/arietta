// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick

// A line to type into, with a word that says what for while it is empty.
Rectangle {
    id: field
    property alias text: input.text
    property string hint
    property string name: hint         // for a screen reader, where the hint does not say enough
    property bool secret: false        // what is typed is not shown (a password)
    property bool clearable: false     // a search or a filter: an "×" empties it, and so does Escape
    signal accepted()
    signal editingFinished()           // Enter, or the keys gone elsewhere
    function take() { input.forceActiveFocus() }

    // As wide as its hint needs in the language in use, and `least` at the least (a field whose hint is
    // the only word of what belongs in it must show it whole).
    property real least: 240
    implicitWidth: Math.max(least, said.implicitWidth + 26)
    implicitHeight: 34
    color: Theme.panel
    border.color: input.activeFocus ? Theme.signal : Theme.line

    // The pointer of a line to type into, over all of it, and a click anywhere in it is a click into it.
    HoverHandler { cursorShape: Qt.IBeamCursor }
    TapHandler { onTapped: input.forceActiveFocus() }

    TextInput {
        id: input
        activeFocusOnTab: true
        echoMode: field.secret ? TextInput.Password : TextInput.Normal
        Accessible.name: field.name
        anchors.fill: parent
        anchors.leftMargin: 12
        anchors.rightMargin: clear.visible ? clear.width + 10 : 12
        verticalAlignment: TextInput.AlignVCenter
        color: Theme.paper
        selectionColor: Theme.signal
        selectedTextColor: Theme.night
        font.pixelSize: Theme.normal
        clip: true
        selectByMouse: true
        onAccepted: field.accepted()
        onEditingFinished: field.editingFinished()
        Keys.onPressed: event => editMenu.keys(event)
        // Escape empties a search or filter first (the window's own Escape waits for the next one).
        Keys.onShortcutOverride: event => { if (field.clearable && event.key === Qt.Key_Escape && input.text.length > 0) event.accepted = true }
        Keys.onEscapePressed: event => {
            if (field.clearable && input.text.length > 0) input.text = ""
            else event.accepted = false
        }
        EditMenu { id: editMenu }
        Label2 {
            id: said
            Accessible.ignored: true
            anchors.verticalCenter: parent.verticalCenter
            width: Math.min(implicitWidth, input.width)
            elide: Text.ElideRight
            visible: input.text.length === 0
            text: field.hint
            font.pixelSize: Theme.normal
            color: Theme.faint
        }
    }
    ClearMark {
        id: clear
        visible: field.clearable && input.text.length > 0
        anchors.right: parent.right
        anchors.rightMargin: 6
        anchors.verticalCenter: parent.verticalCenter
        onCleared: {
            input.text = ""
            input.forceActiveFocus()
        }
    }
}
