// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls.Basic

// What makes a thing pressable by everybody: by the pointer (a click), by the keyboard (Tab
// reaches it, Space or Enter presses it) and by a screen reader (it says what the thing is
// called and does, and can press it). Laid over what it presses, as a MouseArea would be;
// `activated` is its click, from wherever it came.
// A click does not give it the keys, only Tab does: after a click the space bar is still the
// player's (Main.qml), and the outline that says where the keys are shows only for the keyboard.
// Inside a row of a list `keyed` is false: there the list has the keys (arrows, Enter, the menu
// key), or a long list would be a hundred stops for Tab.
MouseArea {
    id: press
    // What a screen reader says it is: the words it is made of, unless said otherwise.
    property string name: parent && typeof parent.text === "string" ? parent.text : ""
    property string description
    property Item shownWith: null          // what the page shows when the keys come to it, where that is more than itself (Main.qml, showFocused)
    property int role: Accessible.Button
    property bool checkable: false         // a switch, on or off (`checked`)
    property bool checked: false
    property bool keyed: true
    property real ring: 0                  // how far the outline stands inside the area (negative: outside)
    property bool offersMenu: false        // a right click, the menu key and Shift+F10 ask for `menuAsked`
    // Words shown beside it while the pointer rests on it: for a sign, which says nothing by itself.
    property string tip
    // What a click with Ctrl or Shift does instead, given the keys held (in a row of a list: it chooses the row).
    property var withKeys: null
    signal activated()
    signal menuAsked()

    anchors.fill: parent
    hoverEnabled: true
    cursorShape: Qt.PointingHandCursor
    activeFocusOnTab: keyed && enabled && visible
    acceptedButtons: offersMenu ? Qt.LeftButton | Qt.RightButton : Qt.LeftButton
    onClicked: mouse => {
        if (mouse.button === Qt.RightButton) press.menuAsked()
        else if (withKeys && (mouse.modifiers & (Qt.ControlModifier | Qt.ShiftModifier))) withKeys(mouse.modifiers)
        else press.activated()
    }

    // Space and Enter press it, once however long they are held; with the keys on it they are its
    // own, not the shortcuts' (the space bar plays and pauses everywhere else).
    function presses(event) {
        return (event.modifiers & ~Qt.KeypadModifier) === Qt.NoModifier
               && (event.key === Qt.Key_Space || event.key === Qt.Key_Return || event.key === Qt.Key_Enter)
    }
    Keys.onShortcutOverride: event => event.accepted = presses(event)
    Keys.onPressed: event => {
        if (presses(event)) {
            event.accepted = true
            if (!event.isAutoRepeat) press.activated()
        } else if (offersMenu && (event.key === Qt.Key_Menu || (event.key === Qt.Key_F10 && event.modifiers === Qt.ShiftModifier))) {
            event.accepted = true
            press.menuAsked()
        }
    }

    Accessible.role: role
    Accessible.name: name
    Accessible.description: description
    Accessible.focusable: activeFocusOnTab
    Accessible.checkable: checkable
    Accessible.checked: checked
    Accessible.onPressAction: press.activated()
    Accessible.onToggleAction: press.activated()

    Ring {
        anchors.margins: press.ring
        shown: press.activeFocus
    }
    ToolTip {
        visible: press.tip.length > 0 && press.containsMouse
        delay: 500
        text: press.tip
        width: Math.min(implicitWidth, 380)
        contentItem: Text {
            textFormat: Text.PlainText
            wrapMode: Text.WordWrap
            text: press.tip
            color: Theme.paper
            font.family: Theme.face
            font.pixelSize: Theme.small
        }
        background: Rectangle { color: Theme.raised; border.color: Theme.line }
    }
}
