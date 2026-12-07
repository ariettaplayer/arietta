// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick

// What can be done with the text of a line or a page that is typed into or read, as a menu:
// cut, copy, paste, select all. It lies inside the TextInput or TextEdit it is for, and opens
// at a right click on it, or at the menu key or Shift+F10 while that has the keys (the text
// item hands its keys to `keys(event)` from its Keys.onPressed). Text that cannot be changed
// offers copy and select all; hidden text (a password) is not copied out.
Item {
    id: edit
    readonly property Item text: parent
    anchors.fill: parent

    // The menu key and Shift+F10 open the menu at the text cursor; other keys are left alone.
    function keys(event) {
        if (event.key !== Qt.Key_Menu && !(event.key === Qt.Key_F10 && (event.modifiers & Qt.ShiftModifier))) return
        const at = text.cursorRectangle
        offer(text.selectionStart, text.selectionEnd, at.x, at.y + at.height)
        menu.ready()
        event.accepted = true
    }

    // `from`, `to`: the selection as it was (the menu takes the keys from the text, and with them
    // its selection, which each entry puts back before it acts).
    function offer(from, to, x, y) {
        const t = text
        const chosen = to > from
        const changeable = !t.readOnly
        const hidden = t.echoMode !== undefined && t.echoMode !== TextInput.Normal
        const back = () => { t.forceActiveFocus(); t.select(from, to) }
        menu.actions = [
            { text: qsTr("Cut"), enabled: changeable && chosen && !hidden, act: () => { back(); t.cut() } },
            { text: qsTr("Copy"), enabled: chosen && !hidden, act: () => { back(); t.copy() } },
            { text: qsTr("Paste"), enabled: changeable && t.canPaste, act: () => { back(); t.paste() } },
            { text: qsTr("Select all"), enabled: t.length > 0, act: () => { t.forceActiveFocus(); t.selectAll() } }
        ]
        menu.title = t.Accessible.name
        menu.popup(edit, x, y)
    }

    // keys: the menu key or Shift+F10 (keys() above)
    TapHandler {
        id: rightClick
        acceptedButtons: Qt.RightButton
        property int from: 0
        property int to: 0
        onPressedChanged: if (pressed) { from = edit.text.selectionStart; to = edit.text.selectionEnd }
        onTapped: (point) => {
            edit.text.forceActiveFocus()
            edit.offer(from, to, point.position.x, point.position.y)
        }
    }

    RowMenu { id: menu }
}
