// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick

// A line to show how far something is, and to say how far it should be: the place in a track, the volume.
// From the keyboard: Tab reaches it, the arrows move it by `stepSize` (Page Up and Down by four
// times that), Home and End go to its ends. A screen reader is told its name, its value and
// `valueText` (what the value means: "1:23 of 4:05").
Item {
    id: bar
    property real from: 0
    property real to: 1
    property real value: 0
    property bool live: true           // false: nothing to move (nothing plays)
    property string name
    property string valueText
    property real stepSize: (to - from) / 20
    signal moved(real value)

    implicitHeight: 18
    readonly property real shown: area.pressed ? area.dragged : value
    readonly property real share: to > from ? Math.max(0, Math.min(1, (shown - from) / (to - from))) : 0

    function moveBy(steps) {
        if (!live) return
        bar.moved(Math.max(from, Math.min(to, value + steps * stepSize)))
    }
    activeFocusOnTab: live
    Keys.onLeftPressed: moveBy(-1)
    Keys.onRightPressed: moveBy(1)
    Keys.onDownPressed: moveBy(-1)
    Keys.onUpPressed: moveBy(1)
    Keys.onPressed: event => {
        if (event.key === Qt.Key_PageUp) moveBy(4)
        else if (event.key === Qt.Key_PageDown) moveBy(-4)
        else if (event.key === Qt.Key_Home && live) bar.moved(from)
        else if (event.key === Qt.Key_End && live) bar.moved(to)
        else return
        event.accepted = true
    }
    Accessible.role: Accessible.Slider
    Accessible.name: name
    Accessible.description: valueText
    Accessible.focusable: live
    Accessible.onIncreaseAction: moveBy(1)
    Accessible.onDecreaseAction: moveBy(-1)

    Rectangle {
        id: track
        anchors.verticalCenter: parent.verticalCenter
        width: parent.width
        height: 3
        color: Theme.line
        Rectangle {
            width: parent.width * bar.share
            height: parent.height
            color: bar.live ? Theme.paper : Theme.faint
        }
    }
    Rectangle {
        visible: bar.live && (area.containsMouse || area.pressed || bar.activeFocus)
        x: track.width * bar.share - width / 2
        anchors.verticalCenter: parent.verticalCenter
        width: 3
        height: 13
        color: Theme.signal
    }
    Ring { anchors.margins: -4; shown: bar.activeFocus }
    // keys: the bar's own (arrows, Home, End)
    MouseArea {
        id: area
        property real dragged: 0
        anchors.fill: parent
        hoverEnabled: true
        enabled: bar.live
        function at(x) { return bar.from + Math.max(0, Math.min(1, x / width)) * (bar.to - bar.from) }
        onPressed: mouse => dragged = at(mouse.x)
        onPositionChanged: mouse => { if (pressed) dragged = at(mouse.x) }
        onReleased: bar.moved(dragged)
    }
}
