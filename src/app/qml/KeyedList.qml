// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls.Basic
import "ViewKeys.js" as ViewKeys

// A list that the keyboard and a screen reader can use as well as the pointer (ViewKeys.js):
// one stop for Tab, the arrows through its rows, Enter for `chosen`, the menu key, Shift+F10 or
// a right click for `menuAsked`, which the page answers with `offer([{ text, act }], over)`.
// A row (the delegate) says what it is with Accessible.name, and draws `Ring` while it is the
// current row and the list has the keys (`keysHere`).
ListView {
    id: view
    property string name                   // the list's own name, for a screen reader
    readonly property bool keysHere: activeFocus
    signal chosen(int index)
    signal menuAsked(int index, Item over)
    signal otherKey(var event)             // a key the list itself did not take (the page may: a rating)

    function offer(actions, over) { menu.offer(actions, over) }
    // A row clicked becomes the current one, so that the keyboard goes on from there.
    function clickedAt(index) { currentIndex = index }
    function rightClickedAt(index, over) {
        currentIndex = index
        menuAsked(index, over)
    }

    activeFocusOnTab: count > 0
    keyNavigationEnabled: true
    highlightMoveDuration: 0
    Accessible.role: Accessible.List
    Accessible.name: name
    onActiveFocusChanged: if (activeFocus && count > 0 && (currentIndex < 0 || currentIndex >= count)) currentIndex = 0
    Keys.onPressed: event => {
        if (ViewKeys.press(view, event)) event.accepted = true
        else view.otherKey(event)
    }
    RowMenu { id: menu }
}
