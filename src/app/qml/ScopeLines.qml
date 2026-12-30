// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick

// The oscilloscope on a measuring grid: both channels at the same instant and on the same scale, 33 ms from left to right, each a
// thread of light (shaders/trace.frag) with what it was up to a quarter of a second before, fading. Needs a graphics card.
Item {
    id: scope
    required property var sound
    // (The places and the thickness sound_pictures.cpp knows, for the limit of flashing.)
    readonly property real wide: width - 80
    readonly property real thick: Math.max(1.8, wide * 0.0032)
    readonly property real line: Math.max(1, Math.round(height / 1300))      // of the grid
    readonly property real faint: Math.max(0.5, Math.min(1, width / 1700))        // (a line is a pixel, however small the picture)
    readonly property rect grid: Qt.rect(52, height * 0.07, wide, height * 0.86)
    readonly property var inks: ["#FF6A50", "#3FD9D3"]

    Item {                                   // what stands still, drawn once
        anchors.fill: parent
        layer.enabled: true
        ShaderEffect {
            anchors.fill: parent
            readonly property color lit: "#28323A"
            readonly property color dark: "#0A0F12"
            readonly property color foot: "#0A0E11"
            readonly property real spread: 0.27
            fragmentShader: "qrc:/arietta/shaders/wall.frag.qsb"
        }
        Item {
            x: scope.grid.x; y: scope.grid.y
            width: scope.grid.width; height: scope.grid.height
            Rectangle { anchors.fill: parent; color: "#0E0D13"; opacity: 0.35; radius: 6 }
            component Upright: Rectangle { height: parent.height; width: scope.line; color: "#8FB0B8" }
            component Level: Rectangle { width: parent.width; height: scope.line; color: "#8FB0B8" }
            // Ten parts across and eight down, each in fifths and in quarters.
            Repeater {
                model: 49
                Upright {
                    required property int index
                    x: Math.round((index + 1) * parent.width / 50)
                    opacity: ((index + 1) % 5 === 0 ? 0.27 : 0.10) * scope.faint
                }
            }
            Repeater {
                model: 31
                Level {
                    required property int index
                    y: Math.round((index + 1) * parent.height / 32)
                    opacity: ((index + 1) % 4 === 0 ? 0.25 : 0.10) * scope.faint
                }
            }
            // Fine marks along the middle lines.
            Repeater {
                model: 99
                Rectangle {
                    required property int index
                    x: Math.round((index + 1) * parent.width / 100)
                    y: Math.round(parent.height / 2) - height / 2
                    width: scope.line; height: Math.max(5, scope.height * 0.0105)
                    color: "#8FB0B8"; opacity: 0.30 * scope.faint
                }
            }
            Repeater {
                model: 63
                Rectangle {
                    required property int index
                    x: Math.round(parent.width / 2) - width / 2
                    y: Math.round((index + 1) * parent.height / 64)
                    height: scope.line; width: Math.max(5, scope.height * 0.0105)
                    color: "#8FB0B8"; opacity: 0.30 * scope.faint
                }
            }
            Repeater {                       // where each channel is at rest
                model: 2
                Level {
                    required property int index
                    y: Math.round((index * 2 + 1) * parent.height / 4)
                    color: scope.inks[index]; opacity: 0.34
                }
            }
            Rectangle {
                anchors.fill: parent
                color: "transparent"; radius: 6
                border.width: Math.max(1, scope.line); border.color: "#47555B"
            }
            Rectangle {                      // the light on its upper edge
                anchors.horizontalCenter: parent.horizontalCenter
                y: 0
                width: parent.width * 0.26; height: Math.max(1, scope.line)
                gradient: Gradient {
                    orientation: Gradient.Horizontal
                    GradientStop { position: 0; color: "#00B8D4E0" }
                    GradientStop { position: 0.5; color: "#C0B8D4E0" }
                    GradientStop { position: 1; color: "#00B8D4E0" }
                }
            }
        }
        Repeater {
            model: 2
            Text {
                required property int index
                x: (52 - width) / 2
                y: scope.height * (0.285 + 0.43 * index) - height / 2
                textFormat: Text.PlainText
                text: index ? qsTr("R") : qsTr("L")
                color: scope.inks[index]
                font.family: Theme.face
                font.pixelSize: Math.max(12, Math.min(22, scope.height * 0.015))
                Accessible.ignored: true
            }
        }
    }
    SoundRows {
        id: kept
        sound: scope.sound
        of: SoundRows.Lines
    }
    Repeater {
        model: 2
        Item {
            id: lane
            required property int index
            // Half the picture each: a line may leave its own part of the grid at the loudest, and its light does.
            y: index * height
            width: scope.width; height: scope.height / 2
            component Part: ShaderEffect {
                readonly property var rows: kept
                readonly property size size: Qt.size(lane.width, lane.height)
                readonly property vector4d place: Qt.vector4d(52, 52 + scope.wide, scope.height * (0.07 + 0.43 * lane.index) - lane.y, scope.height * 0.43)
                readonly property real half_: scope.thick / 2
                readonly property int channel: lane.index
                readonly property int seen: kept.rows
                readonly property real phase: kept.phase
                readonly property color ink: lane.index ? "#1CCFCB" : "#FF4A36"
                readonly property color core: lane.index ? "#9CFBF8" : "#FFC2AE"
            }
            Part {                           // the light round the line, which needs no more than a sixteenth of the points
                anchors.fill: parent
                layer.enabled: true
                layer.smooth: true
                layer.textureSize: Qt.size(Math.ceil(width / 4), Math.ceil(height / 4))
                fragmentShader: "qrc:/arietta/shaders/scopeglow.frag.qsb"
            }
            Part {
                anchors.fill: parent
                fragmentShader: "qrc:/arietta/shaders/trace.frag.qsb"
            }
        }
    }
}
