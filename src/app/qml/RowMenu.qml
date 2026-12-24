// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls.Basic

// What can be done with a row of a list, as a menu: opened by the menu key or Shift+F10 on the
// row the keys are on, or by a right click on a row. `offer(actions, over)` with actions as
// [{ text, act, enabled, checked }] (act: a function; enabled: false greys an entry out, the keys
// pass it by; checked, where given: an entry that is on or off), over: the row it opens beside.
// The first entry that can act is ready for the keys at once (Up and Down, Enter, Escape), and
// the menu carries the row's own name for a screen reader.
Menu {
    id: menu
    property var actions: []
    // Some Qt versions still give the menu the keys when its action
    // opens another page. Remember the view through that action.
    property Item origin: null
    property bool fromKeyboard: false
    // Opened by a button, which closes it again: a press on the button must not close it before the
    // click arrives, which then opened it anew. (Beside a row a press anywhere closes it.)
    property bool ofButton: false
    closePolicy: ofButton ? Popup.CloseOnEscape | Popup.CloseOnPressOutsideParent : Popup.CloseOnEscape | Popup.CloseOnPressOutside
    onClosed: Qt.callLater(clearOrigin)
    function clearOrigin() { if (!visible) fromKeyboard = false }
    function offer(list, over) {
        if (ofButton && visible) {
            close()
            return
        }
        fromKeyboard = origin?.activeFocus ?? false
        actions = list
        title = over ? over.Accessible.name : ""
        if (over) popup(over, over.width > 300 ? 40 : 0, over.height)
        else popup()
        ready()
    }
    // The keys on the first entry that can act (on one that cannot, they were on nothing).
    function ready() {
        currentIndex = Math.max(0, actions.findIndex(a => a.enabled !== false))
    }
    padding: 4
    background: Rectangle {
        implicitWidth: 240
        color: Theme.panel
        border.color: Theme.line
    }
    Instantiator {
        model: menu.actions
        delegate: MenuItem {
            id: item
            required property var modelData
            text: modelData.text
            enabled: modelData.enabled !== false
            checkable: modelData.checked !== undefined
            checked: modelData.checked === true
            Accessible.name: modelData.text
            implicitHeight: 34
            onTriggered: modelData.act()
            indicator: Rectangle {
                visible: item.checkable
                x: 12
                anchors.verticalCenter: parent.verticalCenter
                width: 10
                height: 10
                color: item.checked ? (item.enabled ? Theme.signal : Theme.faint) : "transparent"
                border.color: item.enabled ? Theme.dim : Theme.faint
            }
            contentItem: Text {
                textFormat: Text.PlainText
                leftPadding: item.checkable ? 30 : 10
                text: item.text
                color: !item.enabled ? Theme.faint : item.highlighted ? Theme.signal : Theme.paper
                font.pixelSize: Theme.normal
                verticalAlignment: Text.AlignVCenter
                elide: Text.ElideRight
            }
            background: Rectangle { color: item.highlighted ? Theme.raised : "transparent" }
        }
        onObjectAdded: (index, object) => menu.insertItem(index, object)
        onObjectRemoved: (index, object) => menu.removeItem(object)
    }
}
