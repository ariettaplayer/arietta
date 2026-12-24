// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick

// A button for what cannot be undone: a first press asks (`sure`: the button says the question,
// lit, for six seconds), a second one does it (`confirmed`). Its second press must be meant: that
// of a double click, or one of a hand that goes on pressing, only has the question stand longer.
// (A library folder went at a double click, with every rating in it, before anything could be read.)
// The question is about `what`: with another in its place it is asked anew.
TextButton {
    id: button
    property bool sure: false
    property var what
    property bool asks: true               // false: too little to ask about, the first press does it
    signal asked()                         // the question comes up now
    signal confirmed()

    lit: sure
    onWhatChanged: sure = false
    onClicked: {
        if (!sure && asks) {
            asked()
            sure = true
            unread.restart()
        } else if (unread.running) {
            unread.restart()
            lapse.restart()
        } else {
            sure = false
            confirmed()
        }
    }
    Timer { id: unread; interval: Math.max(700, Qt.styleHints.mouseDoubleClickInterval + 100) }
    Timer { id: lapse; running: button.sure; interval: 6000; onTriggered: button.sure = false }
}
