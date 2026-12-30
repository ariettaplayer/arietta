// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls.Basic

// What can be done with a row of a list, as a menu: opened by the menu key or Shift+F10 on the
// row the keys are on, or by a right click on a row. `offer(actions, over)` with actions as
// [{ text, act, enabled, checked, key }] (act: a function; enabled: false greys an entry out, the keys
// pass it by; checked, where given: an entry that is on or off; key: what tells it from another of the same words), over: the row it opens beside.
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
    // For a list that changes while it is open: the keys stay on the entry they were on, by its key or its words; at first
    // (or where that has gone) they are on the one that is chosen.
    property string last: ""
    // From the list's change until the keys are back in their place: Qt may hand them to an entry that has just come, which is
    // not the one the listener was on.
    property bool changing: false
    function goOnSoon() {
        if (!opened) return
        changing = true
        Qt.callLater(goOn, false)
    }
    function goOn(anew) {
        const on = anew ? "" : last
        changing = false
        let at = actions.findIndex(a => a.enabled !== false && (a.key ?? a.text) === on)
        if (at < 0) at = actions.findIndex(a => a.enabled !== false && a.checked === true)
        if (at < 0) ready()
        else currentIndex = at
        const now = actions[currentIndex]
        if (now) last = now.key ?? now.text
    }
    // As Qt's own, but told where the keys are instead of bound to it: the view moves its place itself when
    // entries come or go above it, which Qt complains of for its own.
    contentItem: ListView {
        id: entries
        implicitHeight: contentHeight
        model: menu.contentModel
        interactive: Window.window ? contentHeight + menu.topPadding + menu.bottomPadding > menu.height : false
        clip: true
        ScrollIndicator.vertical: ScrollIndicator { }
        Connections {
            target: menu
            function onCurrentIndexChanged() { entries.currentIndex = menu.currentIndex }
        }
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
            // Closed first: what it does may give the menu another list (the settings list the outputs anew, which
            // this menu may be of), and an entry gone with the old one no longer closes it.
            onTriggered: {
                const act = modelData.act
                menu.dismiss()
                act()
            }
            onHighlightedChanged: if (highlighted && !menu.changing) menu.last = modelData.key ?? modelData.text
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
