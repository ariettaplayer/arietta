// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Effects

// Two VU meters of glass on a dark panel: figures of warm light, a needle that is a thread of it, from -20 to +3 VU (0 VU at
// -6 dBFS, so that a loud master of today swings about the top of the scale). What stands still is drawn once for each size
// (shaders/meter.frag), what moves at every frame (shaders/needle.frag). The panel and its glass are a generated picture
// (scenes/meters.jpg) whose reflections lie over the needles; where it cannot be had they are drawn. Needs a graphics card
// (VuDial.qml does not).
// Places are in the units of the drawing, 2576 by 1449, in which the shaders count too.
Item {
    id: meters
    property var values: []                 // the needles, in VU: left, right
    property var peaks: []                  // dBFS: left, right (and more, which is not looked at)
    property url picture: "qrc:/arietta/scenes/meters.jpg"

    readonly property real unit: Math.max(0.02, Math.min(width / 2576, height / 960))
    readonly property point origin: Qt.point((width - 2576 * unit) / 2, height / 2 - 727 * unit)
    readonly property real aside: 1277      // from the left meter to the right one

    // Where a reading lies: a VU meter is linear in voltage, so the decibels crowd to the
    // left; a needle stops at a pin just past either end, as on a real meter. Degrees from upright.
    function angle(db) {
        const lo = Math.pow(10, -20 / 20), hi = Math.pow(10, 3 / 20)
        const v = (Math.pow(10, Math.max(-22, Math.min(5, db)) / 20) - lo) / (hi - lo)
        return Math.max(-52, Math.min(52, -50 + v * 100))
    }

    Image {
        id: glass
        readonly property real plated: status === Image.Ready ? 1 : 0
        visible: false                      // (only what the shaders draw from)
        source: meters.picture
        mipmap: true
    }
    Item {
        anchors.fill: parent
        layer.enabled: true                 // (kept as drawn until something of it changes)
        ShaderEffect {
            anchors.fill: parent
            readonly property real unit: meters.unit
            readonly property size size: Qt.size(width, height)
            readonly property point origin: meters.origin
            readonly property var plate: glass
            readonly property real plated: glass.plated
            fragmentShader: "qrc:/arietta/shaders/meter.frag.qsb"
        }
        MultiEffect {                       // the light round the figures
            anchors.fill: words
            source: words
            blurEnabled: true
            blur: 1
            blurMax: 32
            blurMultiplier: Math.max(0, meters.unit * 1.1 - 0.35)
            autoPaddingEnabled: false
            brightness: 0.05
            opacity: 0.85
        }
        Item {
            id: words
            anchors.fill: parent
            layer.enabled: true
            Item {
                x: meters.origin.x
                y: meters.origin.y
                scale: meters.unit
                Repeater {
                    model: 2
                    Item {
                        id: face
                        required property int index
                        readonly property bool legible: meters.unit > 0.17       // (the small print in a small window)
                        x: index * meters.aside
                        component Word: Text {
                            property real cx
                            property real cy
                            x: cx - width / 2
                            y: cy - height / 2
                            textFormat: Text.PlainText
                            renderType: Text.CurveRendering      // (sharp at every size it is drawn at)
                            font.family: Theme.face
                            font.pixelSize: 47
                            color: "#FFD08B"
                            Accessible.ignored: true
                        }
                        Repeater {
                            model: [-20, -10, -7, -5, -3, -2, -1, 0, 1, 2, 3]
                            Word {
                                required property int modelData
                                readonly property real a: meters.angle(modelData) * Math.PI / 180
                                cx: 653 + 596 * Math.sin(a)
                                cy: 1022 - 596 * Math.cos(a)
                                text: modelData > 0 ? qsTr("+%1").arg(modelData) : String(Math.abs(modelData))
                                color: modelData > 0 ? "#FF4D33" : "#FFD08B"
                                font.letterSpacing: modelData === 1 ? -6 : 0
                                font.weight: Font.Bold
                            }
                        }
                        Repeater {
                            model: [20, 40, 60, 80, 100]
                            Word {
                                required property int modelData
                                readonly property real a: (-50 + (modelData / 100 - 0.1) / (Math.pow(10, 3 / 20) - 0.1) * 100) * Math.PI / 180
                                cx: 653 + 455 * Math.sin(a)
                                cy: 1022 - 455 * Math.cos(a)
                                text: modelData === 100 ? "100%" : String(modelData)
                                visible: face.legible
                                font.pixelSize: 30
                                color: "#8E9194"
                            }
                        }
                        Word { cx: 651; cy: 727; text: "VU"; font.pixelSize: 88; font.weight: Font.Bold; color: "#8DF7FC" }
                        Word { cx: 209; cy: 1012; text: face.index ? qsTr("R") : qsTr("L"); font.weight: Font.Bold }
                        Word { cx: 1058 - width / 2; cy: 1017; text: qsTr("Peak"); visible: face.legible; font.pixelSize: 36; color: "#A3A4A7" }
                    }
                }
            }
        }
    }

    Repeater {
        model: 2
        ShaderEffect {
            id: needle
            required property int index
            objectName: "vuNeedle"
            readonly property real reading: meters.values.length > index ? meters.values[index] : -20
            readonly property real peak: meters.peaks.length > index ? meters.peaks[index] : -120
            readonly property real unit: meters.unit
            readonly property size size: Qt.size(width, height)
            readonly property real angle: meters.angle(reading) * Math.PI / 180
            property real lamp: 0
            readonly property real aside: index * meters.aside
            readonly property var plate: glass
            readonly property real plated: glass.plated
            x: meters.origin.x + (110 + index * meters.aside) * unit
            y: meters.origin.y + 349 * unit
            width: 1078 * unit
            height: 757 * unit
            fragmentShader: "qrc:/arietta/shaders/needle.frag.qsb"

            // The lamp blinks where the music jumps up to full scale: the samples' peak there, and the needle well above where it
            // has lately been. By the peak alone it never went out, since a loud master of today is there all the time.
            property real lately: -20
            property bool over: false
            onReadingChanged: {
                lately += (reading - lately) * 0.012
                over = peak > -1 && reading > lately + 3
            }
            onOverChanged: if (over) blink.restart()
            SequentialAnimation {
                id: blink
                NumberAnimation { target: needle; property: "lamp"; to: 1; duration: 40 }
                PauseAnimation { duration: 80 }
                NumberAnimation { target: needle; property: "lamp"; to: 0; duration: 250 }
            }
        }
    }
}
