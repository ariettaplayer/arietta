// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Layouts

// One setting: what it is called, and beside it what it can be. What does not fit beside each other
// goes on in the next line, and where there is little room (a small window, large words, a language
// that needs more of it) under the name. A plain row that gives no way would run out of the page,
// and widen it: every paragraph of the page then runs out with it.
GridLayout {
    id: row
    property string title
    property real titleWidth: 260      // 0: as wide as the words are
    default property alias choices: beside.data
    readonly property bool narrow: width < 520

    Layout.fillWidth: true
    Layout.minimumWidth: 0
    columns: narrow ? 1 : 2
    columnSpacing: titleWidth > 0 ? 8 : 18
    rowSpacing: 6
    Label2 {
        text: row.title
        wrapMode: Text.Wrap
        elide: Text.ElideNone
        Layout.fillWidth: row.narrow
        Layout.preferredWidth: row.titleWidth > 0 ? row.titleWidth : implicitWidth
    }
    Flow {
        id: beside
        Layout.fillWidth: true
        spacing: 8
    }
}
