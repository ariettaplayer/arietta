// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick

// A button made of a word. `strong`: the one thing to do on a page. `lit`: a switch that is on.
// Tab reaches it and Space or Enter presses it (Press.qml); `name` is what a screen reader says
// where the word alone does not say enough.
Rectangle {
    id: button
    property string text
    property string name: text
    property bool keyed: true             // false inside a row of a list (the list has the keys there)
    property bool strong: false
    property bool lit: false
    property bool enabledNow: true
    property int role: Accessible.Button  // Accessible.PageTab for one of a row that chooses what is shown
    signal clicked()
    // A word in place of the button's own for a moment, to say that what was asked is done
    // ("added"): where the thing itself happens elsewhere on the screen.
    property string saidWord: ""
    function said(word) {
        saidWord = word
        saidTimer.restart()
    }
    Timer { id: saidTimer; interval: 1600; onTriggered: button.saidWord = "" }

    implicitWidth: Math.max(label.implicitWidth, own.implicitWidth) + 28
    implicitHeight: 34
    color: strong ? (area.containsMouse ? Qt.lighter(Theme.signal, 1.1) : Theme.signal) : area.containsMouse ? Theme.raised : "transparent"
    border.color: strong ? "transparent" : lit || saidWord.length > 0 ? Theme.signal : Theme.line
    border.width: 1
    opacity: enabledNow ? 1 : 0.4

    Text {
        textFormat: Text.PlainText
        Accessible.ignored: true
        id: label
        anchors.centerIn: parent
        text: button.saidWord.length > 0 ? button.saidWord : button.text
        color: button.strong ? Theme.night : button.lit || button.saidWord.length > 0 ? Theme.signal : Theme.paper
        font.family: Theme.face
        font.pixelSize: Theme.small
        font.bold: button.strong
        font.capitalization: Font.AllUppercase
        font.letterSpacing: 1.2
    }
    // The button keeps the width of its own word while it says another.
    Text {
        textFormat: Text.PlainText
        id: own
        visible: false
        text: button.text
        font: label.font
    }
    Press {
        id: area
        name: button.name
        role: button.role
        keyed: button.keyed
        checkable: button.lit             // a switch that is on is said to be so
        checked: button.lit
        enabled: button.enabledNow
        onActivated: button.clicked()
    }
}
