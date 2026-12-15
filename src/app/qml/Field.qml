// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick

// A line to type into, with a word that says what for while it is empty.
Rectangle {
    id: field
    property alias text: input.text
    property string hint
    property bool secret: false        // what is typed is not shown (a password)
    signal accepted()
    signal editingFinished()           // Enter, or the keys gone elsewhere
    function take() { input.forceActiveFocus() }

    implicitWidth: 240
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
        Accessible.name: field.hint
        anchors.fill: parent
        anchors.leftMargin: 12
        anchors.rightMargin: 12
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
        EditMenu { id: editMenu }
        Label2 {
            Accessible.ignored: true
            anchors.verticalCenter: parent.verticalCenter
            visible: input.text.length === 0
            text: field.hint
            font.pixelSize: Theme.normal
            color: Theme.faint
        }
    }
}
