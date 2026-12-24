// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls.Basic

// One choice among several, as a button that says what is chosen and opens the list of them.
// The first of `options` is "everything" (or the usual order): another one is lit, so that a
// page that shows less than all says so.
// From the keyboard: Tab reaches it, Space or Enter opens the list, the arrows go through it,
// Enter chooses, Escape closes it; the keys are back on the choice afterwards.
Rectangle {
    id: choice
    property string name               // what is chosen, for a screen reader ("Order", "Kind")
    property var options: []           // [{ value, text, note }]: note, if any, stands dimmed beside the text in the list (a long one under it)
    property var value
    property string prompt            // a jump menu has no persistent selection
    property int menuWidth: 220
    property bool lights: true         // lit when something other than the first is chosen
    signal chosen(var value)
    readonly property int at: {
        for (let i = 0; i < options.length; ++i)
            if (options[i].value === value) return i
        return 0
    }
    readonly property bool narrowed: lights && at > 0

    implicitWidth: word.implicitWidth + 42
    implicitHeight: 34
    color: area.containsMouse || list.opened ? Theme.raised : "transparent"
    border.color: narrowed ? Theme.signal : Theme.line
    border.width: 1

    Text {
        textFormat: Text.PlainText
        Accessible.ignored: true
        id: word
        x: 14
        width: Math.min(implicitWidth, choice.width - 42)
        elide: Text.ElideRight
        anchors.verticalCenter: parent.verticalCenter
        text: choice.prompt || (choice.options.length > 0 ? choice.options[choice.at].text : "")
        color: choice.narrowed ? Theme.signal : Theme.paper
        font.family: Theme.face
        font.pixelSize: Theme.small
        font.capitalization: Font.AllUppercase
        font.letterSpacing: 1.2
    }
    Chevron {
        anchors.right: parent.right
        anchors.rightMargin: 12
        anchors.verticalCenter: parent.verticalCenter
        color: choice.narrowed ? Theme.signal : Theme.dim
    }
    Press {
        id: area
        role: Accessible.ComboBox
        name: choice.name
        description: word.text
        onActivated: {
            list.keysBack = area.activeFocus
            list.opened ? list.close() : list.open()
        }
    }

    Popup {
        id: list
        property bool keysBack: false      // opened from the keyboard: the keys go back to the choice when it closes
        // Under the button, or above it where there is too little room below, and never over it: the
        // second click of a double click fell on what lay there then, and chose it (on the CD's page
        // another album's names, kept for the disc).
        property bool above: false
        property real room: 420
        function place() {
            const top = choice.mapToItem(choice.Overlay.overlay, 0, 0).y - 6          // (2 to the button, 4 to the window's edge)
            const below = choice.Overlay.overlay.height - top - choice.height - 12
            const most = Math.min(420, choice.options.reduce((sum, o) => sum + (o.note ? 52 : 32), 2 * padding))
            above = below < most && top > below
            room = Math.max(100, above ? top : below)
        }
        onAboutToShow: place()
        focus: true
        closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutsideParent      // (the button closes it itself: a press on it closed the list, and the click opened it again)
        onClosed: if (keysBack) area.forceActiveFocus()
        y: above ? -height - 2 : choice.height + 2
        width: Math.max(choice.width, choice.menuWidth)
        leftMargin: 4
        rightMargin: 4
        height: Math.min(items.contentHeight + 2 * padding, 420, room)
        padding: 4
        background: Rectangle { color: Theme.panel; border.color: Theme.line }
        onOpened: {
            items.currentIndex = choice.at
            items.positionViewAtIndex(choice.at, ListView.Contain)
            items.forceActiveFocus()
        }
        contentItem: ListView {
            id: items
            model: choice.options
            focus: true
            keyNavigationWraps: false
            Accessible.role: Accessible.List
            Accessible.name: choice.name
            function take() {
                if (currentIndex < 0) return
                list.close()
                choice.chosen(choice.options[currentIndex].value)
            }
            Keys.onReturnPressed: take()
            Keys.onEnterPressed: take()
            Keys.onSpacePressed: take()
            clip: true
            boundsBehavior: Flickable.StopAtBounds
            ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }
            delegate: Rectangle {
                id: item
                required property var modelData
                required property int index
                // A note that would leave the text no room stands under it: on the CD's page the
                // editions' words took all of the row, and no album had a title.
                readonly property bool under: note.implicitWidth > width / 2 && words.implicitWidth + note.implicitWidth + 30 > width
                width: ListView.view.width
                height: under ? 52 : 32
                color: over.containsMouse || ListView.isCurrentItem ? Theme.raised : "transparent"
                Accessible.role: Accessible.ListItem
                Accessible.name: item.modelData.text + (item.modelData.note ? ", " + item.modelData.note : "")
                Accessible.selected: !choice.prompt && item.index === choice.at
                Text {
                    textFormat: Text.PlainText
                    Accessible.ignored: true
                    id: words
                    x: 10
                    width: parent.width - (item.under ? 20 : 30 + note.width)
                    y: item.under ? 7 : Math.round((parent.height - height) / 2)
                    text: item.modelData.text
                    color: !choice.prompt && item.index === choice.at ? Theme.signal : Theme.paper
                    font.pixelSize: Theme.normal
                    elide: Text.ElideRight
                }
                Label2 {
                    Accessible.ignored: true
                    id: note
                    x: parent.width - 10 - width
                    width: item.under ? parent.width - 20 : implicitWidth
                    y: item.under ? parent.height - height - 7 : Math.round((parent.height - height) / 2)
                    text: item.modelData.note ?? ""
                    color: Theme.faint
                    elide: Text.ElideRight
                }
                // keys: the list's own (Enter, Space)
                MouseArea {
                    id: over
                    anchors.fill: parent
                    hoverEnabled: true
                    cursorShape: Qt.PointingHandCursor
                    onClicked: {
                        list.close()
                        choice.chosen(item.modelData.value)
                    }
                }
            }
        }
    }
}
