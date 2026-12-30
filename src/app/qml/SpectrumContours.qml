// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick

// Both channels' spectra from one line, the left one's upwards and the right one's downwards (shaders/contours.frag): what they are
// now, the highest of late, and the last six tenths of a second sinking to the middle. Needs a graphics card.
Item {
    id: spectrum
    required property var sound
    property var named: []                  // where the frequencies said below are, from the left end (pixels)
    property real inset: 24                 // where the axis begins
    readonly property real light: 40        // free round it, for its light
    SoundRows {
        id: kept
        sound: spectrum.sound
        of: SoundRows.Spectra
    }
    ShaderEffect {
        readonly property var rows: kept
        readonly property size size: Qt.size(width, height)
        readonly property vector4d place: Qt.vector4d(spectrum.light + spectrum.inset, spectrum.light + spectrum.width, height / 2, spectrum.height / 2)
        readonly property color up: "#FF6F55"
        readonly property color down: "#35DAE0"
        readonly property real phase: kept.phase
        readonly property int seen: kept.rows
        x: -spectrum.light
        y: -spectrum.light
        width: spectrum.width + 2 * spectrum.light
        height: spectrum.height + 2 * spectrum.light
        fragmentShader: "qrc:/arietta/shaders/contours.frag.qsb"
    }
    component Thread: Rectangle {             // a line of light, fading at both ends
        id: thread
        property bool upright: false
        gradient: Gradient {
            orientation: thread.upright ? Gradient.Vertical : Gradient.Horizontal
            GradientStop { position: 0; color: "#00FFE9CF" }
            GradientStop { position: thread.upright ? 0.5 : 0.06; color: thread.upright ? "#C8FFE9CF" : "#B0FFE9CF" }
            GradientStop { position: thread.upright ? 0.501 : 0.94; color: thread.upright ? "#C8FFE9CF" : "#B0FFE9CF" }
            GradientStop { position: 1; color: "#00FFE9CF" }
        }
    }
    Thread { x: 0; width: spectrum.width + 24; y: Math.round(spectrum.height / 2) - height / 2; height: Math.max(1, Math.round(spectrum.height / 260)) }
    Repeater {
        model: spectrum.named
        Thread {
            required property real modelData
            upright: true
            x: Math.round(spectrum.inset + modelData)
            y: -spectrum.height * 0.02
            width: 1; height: spectrum.height * 1.04
            opacity: 0.75
        }
    }
}
