// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick

// How much a track is liked: five marks. A click on a mark gives that many; a click on the
// mark it already has takes the rating away. (Ratings read from elsewhere may be halves.)
// From the keyboard (where `keyed`; in a row of a list the list's number keys rate instead):
// the arrows give a mark more or less, 1 to 5 that many, 0 or Delete none.
Item {
    id: rating
    property int value: 0                  // 0: none; otherwise 1 to 10, two for each mark
    property int side: 9
    property bool keyed: true
    // A word beside the marks, where they stand alone (under the title on "Now playing"): five
    // empty squares were not taken for a rating. In a list's column of ratings it is not needed.
    property bool says: false
    property alias spacing: row.spacing
    signal rated(int value)
    readonly property int pointed: {       // the mark the pointer is on, 1 to 5; 0: none
        for (let i = 0; i < marks.count; ++i)
            if (marks.itemAt(i) && marks.itemAt(i).pointedAt) return i + 1
        return 0
    }
    // For a screen reader, which reads a slider's value, its ends and its step from these.
    readonly property int from: 0
    readonly property int to: 10
    readonly property int stepSize: 2
    implicitWidth: row.implicitWidth
    implicitHeight: row.implicitHeight

    activeFocusOnTab: keyed
    Keys.onRightPressed: rated(Math.min(10, (Math.floor(value / 2) + 1) * 2))
    Keys.onLeftPressed: rated(Math.max(0, (Math.ceil(value / 2) - 1) * 2))
    Keys.onPressed: event => {
        if (event.key >= Qt.Key_1 && event.key <= Qt.Key_5) rated((event.key - Qt.Key_0) * 2)
        else if (event.key === Qt.Key_0 || event.key === Qt.Key_Delete || event.key === Qt.Key_Backspace) rated(0)
        else return
        event.accepted = true
    }
    Accessible.role: Accessible.Slider
    Accessible.name: qsTr("Rating")
    Accessible.description: value > 0 ? qsTr("%1 of 5 marks").arg((value / 2).toLocaleString(Qt.locale(), "f", value % 2)) : qsTr("not rated")
    Accessible.focusable: keyed
    Accessible.onIncreaseAction: rated(Math.min(10, (Math.floor(value / 2) + 1) * 2))
    Accessible.onDecreaseAction: rated(Math.max(0, (Math.ceil(value / 2) - 1) * 2))

    Row {
        id: row
        spacing: 4
        Repeater {
            id: marks
            model: 5
            Rectangle {
                required property int index
                readonly property bool pointedAt: area.containsMouse
                readonly property int upTo: rating.pointed > 0 ? rating.pointed * 2 : rating.value
                width: rating.side
                height: rating.side
                color: "transparent"
                border.width: 1
                border.color: upTo >= index * 2 + 1 ? (rating.pointed > 0 ? Theme.paper : Theme.signal) : Theme.faint
                // Filled for a whole mark, half of it for a half.
                Rectangle {
                    width: parent.upTo >= parent.index * 2 + 2 ? parent.width : parent.upTo === parent.index * 2 + 1 ? parent.width / 2 : 0
                    height: parent.height
                    color: rating.pointed > 0 ? Theme.paper : Theme.signal
                }
                // keys: the rating's own (arrows, 0 to 5)
                MouseArea {
                    id: area
                    anchors.fill: parent
                    anchors.margins: -3
                    hoverEnabled: true
                    cursorShape: Qt.PointingHandCursor
                    onClicked: rating.rated(rating.value === (parent.index + 1) * 2 ? 0 : (parent.index + 1) * 2)
                }
            }
        }
        Label2 {
            visible: rating.says
            anchors.verticalCenter: parent.verticalCenter
            leftPadding: 6
            caps: true
            color: rating.pointed > 0 ? Theme.paper : Theme.dim
            text: rating.pointed > 0 ? (rating.pointed * 2 === rating.value ? qsTr("no rating") : qsTr("%1 of 5").arg(rating.pointed))
                                     : rating.value > 0 ? "" : qsTr("rate it")
        }
    }
    Ring { anchors.margins: -4; shown: rating.activeFocus }
}
