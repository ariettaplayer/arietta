// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick

// The spectrum as 48 glass tubes with the light standing in them, each as high as the loudest of its bands (-84 dB at the floor, a
// line each 12 dB), and a mark of light at the highest it was, which waits and falls. shaders/tubes.frag; needs a graphics card.
Item {
    id: picture
    required property var sound
    property var marks: []                  // the frequencies to name, Hz
    property int heard: 20000               // hearing ends about there: that line is a little clearer
    readonly property real side: 40         // free on the left and right (sound_pictures.cpp knows it, for the limit of flashing)
    readonly property real roof: 40
    readonly property real letters: Math.max(11, Math.min(26, height * 0.0165))
    readonly property real floor: Math.round(height - Math.max(30, letters * 2.6))
    readonly property real tall: floor - roof
    readonly property real faint: Math.max(0.55, Math.min(1, width / 1700))      // (a line is a pixel, however small the picture)
    readonly property real ledge: (width - 2 * side) / 48 * 0.18       // how far the shelf comes forward
    function high(hz) { return side + Math.log(hz / 20) / Math.log(sound.top / 20) * (width - 2 * side) }

    // What stands still: drawn once.
    Item {
        anchors.fill: parent
        layer.enabled: true
        ShaderEffect {                       // the wall behind, lit from above
            anchors.fill: parent
            readonly property color lit: "#2A2D34"
            readonly property color dark: "#090C0F"
            readonly property color foot: "#0C0B0B"
            readonly property real spread: 0.40
            fragmentShader: "qrc:/arietta/shaders/wall.frag.qsb"
        }
        Repeater {                           // each 12 dB
            model: 7
            Rectangle {
                required property int index
                y: Math.round(picture.roof + index * picture.tall / 7)
                width: picture.width; height: 1
                color: "#C6D2D6"; opacity: 0.24 * picture.faint
            }
        }
        Repeater {                           // and each 3 dB at the edges
            model: 56
            Rectangle {
                required property int index
                readonly property int step: index >> 1
                width: Math.max(4, picture.letters * (step % 4 === 0 ? 1.5 : 0.85))
                x: index & 1 ? picture.width - width : 0
                y: Math.round(picture.roof + step * picture.tall / 28)
                height: 1
                color: "#C6D2D6"; opacity: step % 4 === 0 ? 0.42 : 0.28
            }
        }
        // The tenths of each decade, as on logarithmic paper.
        Repeater {
            model: [30, 40, 60, 70, 80, 90, 300, 400, 600, 700, 800, 900, 3000, 4000, 6000, 7000, 8000, 9000]
            Rectangle {
                required property int modelData
                x: Math.round(picture.high(modelData))
                width: 1; height: picture.floor
                color: "#C6D2D6"; opacity: 0.15 * picture.faint
            }
        }
        Repeater {
            model: picture.marks
            Rectangle {
                required property int modelData
                x: Math.round(picture.high(modelData))
                width: 1; height: picture.floor
                color: "#C6D2D6"; opacity: (modelData === picture.heard ? 0.40 : 0.24) * picture.faint
            }
        }
        // The shelf they stand on, its edge, and the front of it with the frequencies.
        Rectangle {
            y: picture.floor - picture.ledge * 1.3
            width: parent.width; height: parent.height - y
            color: "#17181A"
        }
        Rectangle {
            y: picture.floor + picture.ledge
            width: parent.width; height: parent.height - y
            color: "#131416"
            Rectangle { width: parent.width; height: Math.max(1, picture.ledge * 0.16); color: "#37393C" }
        }
    }
    SoundRows {
        id: kept
        sound: picture.sound
        of: SoundRows.Bars
    }
    ShaderEffect {
        anchors.fill: parent
        readonly property var rows: kept
        readonly property size size: Qt.size(width, height)
        readonly property vector4d place: Qt.vector4d(picture.side, picture.width - picture.side, picture.roof, picture.floor)
        fragmentShader: "qrc:/arietta/shaders/tubes.frag.qsb"
    }
    Repeater {
        // Those of them whose numbers have room.
        model: {
            const chosen = []
            for (const hz of [1000, 100, 10000, 20000, 40000, 50, 200, 500, 2000, 5000, 30000])
                if (picture.marks.includes(hz) && chosen.every(other => Math.abs(picture.high(hz) - picture.high(other)) >= picture.letters * 2.7)) chosen.push(hz)
            return chosen
        }
        Text {
            required property int modelData
            x: picture.high(modelData) - width / 2
            y: picture.floor + (picture.height - picture.floor - height) * 0.55
            textFormat: Text.PlainText
            text: modelData >= 1000 ? qsTr("%1k").arg(modelData / 1000) : String(modelData)
            color: "#A3A1A6"
            font.family: Theme.face
            font.pixelSize: picture.letters
            Accessible.ignored: true
        }
    }
}
