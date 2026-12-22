// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Effects
import QtQuick.Layouts
import QtQuick.Shapes

// Pictures of what is heard. Each uses the audio at the output (playback.sound,
// sound_pictures.h), at the moment being heard. Each moves calmly on
// purpose: nothing flashes, nothing jumps. The picture is on a dark ground in both looks, as a
// screen is; the choices above it follow the look. The arrows choose, F (or the
// button) fills the screen with it and Escape comes back.
Item {
    id: page
    readonly property string heading: qsTr("Visuals")
    readonly property var names: [qsTr("Oscilloscope"), qsTr("Spectral landscape"), qsTr("Spectrum bars"),
                                  qsTr("VU meters"), qsTr("Levels"), qsTr("Arietta"), qsTr("Album"),
                                  qsTr("Spectrogram"), qsTr("Vectorscope"), qsTr("Magnetic field"), qsTr("Neon Harbour"),
                                  qsTr("Soundstage"), qsTr("Resonance"),
                                  qsTr("Constellation"), qsTr("Vinyl")]
    // Persist the original IDs even when the buttons move. Retired views open Landscape.
    readonly property var ids: [0, 11, 2, 3, 4, 5, 6, 7, 8, 13, 22, 16, 17, 19, 20]
    property int mode: {
        const saved = ids.indexOf(playback.setting("visual", 0))
        return saved < 0 ? 1 : saved
    }
    onModeChanged: playback.setSetting("visual", ids[mode])
    readonly property var sound: playback.sound
    // Glow needs the graphics card: with Qt's software renderer the lines are drawn as they are.
    readonly property bool glows: !compact && GraphicsInfo.api !== GraphicsInfo.Software
    // Whole screen: asked of the window, which hides its rail and header and fills the screen.
    signal wholeScreenAsked()
    property bool wholeScreen: false
    property bool compact: false

    // Fixed colours: the night, paper and signal red of the dark look.
    readonly property color ground: "#131316"
    readonly property color trace: "#F3EFE7"
    readonly property color halo: "#FF5A36"
    readonly property color faint: "#8D8A93"

    // A stacked page or a minimised window stays alive. Analyse audio only
    // while a picture can be seen, including the independent pop-out.
    Loader {
        active: page.visible && page.Window.window?.visible === true && page.Window.visibility !== Window.Minimized
        sourceComponent: QtObject {
            Component.onCompleted: page.sound.look(true, page.compact)
            Component.onDestruction: page.sound.look(false, page.compact)
        }
    }

    function choose(m) { mode = (m + names.length) % names.length }
    component PictureKey: Shortcut { enabled: page.visible && (!page.compact || page.Window.contentItem?.activeFocus === true) }
    PictureKey { sequence: "1"; onActivated: page.choose(0) }
    PictureKey { sequence: "2"; onActivated: page.choose(1) }
    PictureKey { sequence: "3"; onActivated: page.choose(2) }
    PictureKey { sequence: "4"; onActivated: page.choose(3) }
    PictureKey { sequence: "5"; onActivated: page.choose(4) }
    PictureKey { sequence: "6"; onActivated: page.choose(5) }
    PictureKey { sequence: "7"; onActivated: page.choose(6) }
    PictureKey { sequence: "8"; onActivated: page.choose(7) }
    PictureKey { sequence: "9"; onActivated: page.choose(8) }
    PictureKey { sequence: "L"; onActivated: page.choose(1) }
    PictureKey { sequence: "G"; onActivated: page.choose(9) }
    PictureKey { sequence: "N"; onActivated: page.choose(10) }
    PictureKey { sequence: "S"; onActivated: page.choose(11) }
    PictureKey { sequence: "R"; onActivated: page.choose(12) }
    PictureKey { sequence: "C"; onActivated: page.choose(13) }
    PictureKey { sequence: "V"; onActivated: page.choose(14) }
    PictureKey { sequence: "Left"; onActivated: page.choose(page.mode - 1) }
    PictureKey { sequence: "Right"; onActivated: page.choose(page.mode + 1) }
    PictureKey { sequence: "F"; onActivated: page.wholeScreenAsked() }

    // Where a frequency lies across (or up) a length: 20 Hz to 20 kHz.
    function at(hz, length) { return Math.log(hz / 20) / Math.log(1000) * length }
    readonly property var marks: [50, 100, 200, 500, 1000, 2000, 5000, 10000]
    function hzText(hz) { return hz >= 1000 ? qsTr("%1k").arg(hz / 1000) : String(hz) }

    component Glow: MultiEffect {
        visible: page.glows
        shadowEnabled: true
        shadowColor: page.halo
        shadowBlur: 1.0
        shadowOpacity: 0.85
        shadowHorizontalOffset: 0
        shadowVerticalOffset: 0
        blurMax: 48
        autoPaddingEnabled: true
    }
    component Picture: Item {
        property int index
        anchors.fill: parent
        opacity: page.mode === index ? 1 : 0
        visible: opacity > 0
        Behavior on opacity { NumberAnimation { duration: 350; easing.type: Easing.InOutQuad } }
    }
    component Experiment: Picture {
        id: experiment
        required property int kind
        Loader {
            anchors.centerIn: parent
            readonly property bool fills: experiment.kind === SoundArt.Landscape
            width: fills ? parent.width : Math.min(parent.width, parent.height * 16 / 9)
            height: fills ? parent.height : width * 9 / 16
            active: experiment.visible
            sourceComponent: SoundArt {
                id: art
                Component.onCompleted: capture(page.sound, experiment.kind)
                Connections {
                    target: page.sound
                    function onChanged() { art.capture(page.sound, experiment.kind) }
                }
            }
        }
    }
    // The two channels, drawn by StereoArt only while in view.
    component Stereo: Picture {
        id: stereo
        required property int kind
        readonly property alias art: frame
        Item {
            id: frame
            anchors.centerIn: parent
            readonly property bool disc: stereo.kind === StereoArt.Vinyl || stereo.kind === StereoArt.Constellation
            width: Math.min(parent.width, parent.height * (disc ? 1 : 16 / 9))
            height: disc ? width : width * 9 / 16
            Loader {
                anchors.fill: parent
                active: stereo.visible
                sourceComponent: StereoArt { sound: page.sound; picture: stereo.kind }
            }
        }
    }
    // A line in coordinates of 1000 by 500, stretched to the item.
    component Trace: Shape {
        id: t
        property var points: []
        property real lineWidth: 2.2
        property color ink: page.trace
        preferredRendererType: Shape.CurveRenderer
        transform: Scale { xScale: t.width / 1000; yScale: t.height / 500 }
        ShapePath {
            strokeColor: t.ink
            strokeWidth: t.lineWidth
            fillColor: "transparent"
            joinStyle: ShapePath.RoundJoin
            capStyle: ShapePath.RoundCap
            PathPolyline { path: t.points }
        }
    }
    component Small: Text {
        textFormat: Text.PlainText
        color: page.faint
        font.family: Theme.face
        font.pixelSize: 12
        Accessible.ignored: true
    }
    // Frequency lines and their numbers, across.
    component FrequencyGrid: Item {
        anchors.fill: parent
        Repeater {
            model: page.marks
            Item {
                required property var modelData
                x: page.at(modelData, parent.width)
                height: parent.height
                Rectangle { width: 1; height: parent.height - 28; color: page.trace; opacity: 0.06 }
                Small {
                    y: parent.height - 22
                    anchors.horizontalCenter: parent.left
                    text: page.hzText(parent.modelData)
                }
            }
        }
    }

    // 4: two VU meters, as on an amplifier: a needle on a scale from -20 to +3 VU (0 VU at
    // -6 dBFS, so that a loud master of today swings about the top of the scale).
    component VuMeter: Item {
        id: m
        property real value: -20
        property string label
        width: 440
        height: 290
        readonly property real cx: width / 2
        readonly property real cy: height - 30
        required property real magnification
        readonly property real radius: 250
        readonly property real span: 50          // degrees each side of upright
        // Where a reading lies: a VU meter is linear in voltage, so the decibels crowd to the
        // left; a needle stops at a pin just past either end, as on a real meter.
        function angle(db) {
            const lo = Math.pow(10, -20 / 20), hi = Math.pow(10, 3 / 20)
            const v = (Math.pow(10, Math.max(-22, Math.min(5, db)) / 20) - lo) / (hi - lo)
            return Math.max(-span - 2, Math.min(span + 2, -span + v * 2 * span))
        }
        Canvas {
            // Draw the scale at its displayed resolution, including on a large TV.
            width: m.width * m.magnification
            height: m.height * m.magnification
            transformOrigin: Item.TopLeft
            scale: 1 / m.magnification
            onPaint: {
                const g = getContext("2d")
                g.reset()
                g.scale(m.magnification, m.magnification)
                const marks = [-20, -10, -7, -5, -3, -2, -1, 0, 1, 2, 3]
                const toRad = d => (d - 90) * Math.PI / 180
                g.lineWidth = 2
                g.strokeStyle = page.trace
                g.globalAlpha = 0.5
                g.beginPath(); g.arc(m.cx, m.cy, m.radius - 40, toRad(m.angle(-20)), toRad(m.angle(0))); g.stroke()
                g.strokeStyle = page.halo
                g.globalAlpha = 0.9
                g.lineWidth = 4
                g.beginPath(); g.arc(m.cx, m.cy, m.radius - 40, toRad(m.angle(0)), toRad(m.angle(3))); g.stroke()
                g.font = "15px sans-serif"
                g.textAlign = "center"
                for (const db of marks) {
                    const a = toRad(m.angle(db))
                    const r1 = m.radius - 40, r2 = m.radius - (db % 5 === 0 || db === -7 || db === -3 ? 54 : 48)
                    g.strokeStyle = db > 0 ? page.halo : page.trace
                    g.globalAlpha = db > 0 ? 0.9 : 0.6
                    g.lineWidth = 1.5
                    g.beginPath(); g.moveTo(m.cx + r1 * Math.cos(a), m.cy + r1 * Math.sin(a))
                    g.lineTo(m.cx + r2 * Math.cos(a), m.cy + r2 * Math.sin(a)); g.stroke()
                    const rt = m.radius - 22
                    g.fillStyle = db > 0 ? page.halo : "#BDB9B6"
                    g.globalAlpha = 1
                    g.fillText(db > 0 ? qsTr("+%1").arg(db) : String(db), m.cx + rt * Math.cos(a), m.cy + rt * Math.sin(a) + 4)
                }
            }
        }
        Small { x: m.cx - width / 2; y: m.cy - 80; text: qsTr("VU"); font.pixelSize: 16 }
        Small { x: 18; y: m.height - 26; text: m.label; font.pixelSize: 14 }
        // Draw the moving primitives directly. A hidden source behind a
        // MultiEffect can stay cached until an unrelated item repaints.
        Item {
            anchors.fill: parent
            Rectangle {
                x: m.cx - 1.2
                y: m.cy - (m.radius - 34)
                width: 2.4
                height: m.radius - 34
                radius: 1.2
                antialiasing: true
                color: page.trace
                transform: Rotation { origin.x: 1.2; origin.y: m.radius - 34; angle: m.angle(m.value) }
                Rectangle {
                    anchors.fill: parent; anchors.margins: -2
                    radius: width / 2; color: page.halo; opacity: 0.18; z: -1
                }
            }
            Rectangle { x: m.cx - 6; y: m.cy - 6; width: 12; height: 12; radius: 6; color: page.trace }
        }
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: 0

        // The choices, in the look of the rest of the window.
        Flow {
            Layout.fillWidth: true
            Layout.leftMargin: 20
            Layout.rightMargin: 20
            Layout.topMargin: 4
            Layout.bottomMargin: 14
            visible: !page.wholeScreen && !page.compact
            spacing: 6
            Repeater {
                model: page.names
                TextButton {
                    width: implicitWidth - 12
                    role: Accessible.PageTab
                    required property string modelData
                    required property int index
                    text: modelData
                    lit: page.mode === index
                    onClicked: page.choose(index)
                }
            }
        }

        Rectangle {
            id: screen
            objectName: "visualScreen"
            TapHandler {
                onDoubleTapped: page.wholeScreenAsked()
            }
            HoverHandler {
                enabled: page.wholeScreen
                cursorShape: Qt.BlankCursor
            }
            Layout.fillWidth: true
            Layout.fillHeight: true
            color: page.ground
            clip: true
            Accessible.role: Accessible.Graphic
            Accessible.name: page.names[page.mode]
            Accessible.description: qsTr("A picture of what is heard. Use the arrow keys to change it.")

            // Nothing is heard: say so, quietly.
            Small {
                anchors.centerIn: parent
                visible: page.sound.silent
                text: qsTr("Nothing is playing")
                font.pixelSize: 14
                z: 2
            }

            // 1: both channels at the same instant, on the same scale.
            Picture {
                index: 0
                id: scopePicture
                Repeater {
                    model: 2
                    Item {
                        id: lane
                        required property int index
                        width: parent.width - 80
                        height: parent.height * 0.43
                        x: 52
                        y: parent.height * (0.07 + index * 0.43)
                        readonly property color ink: index ? "#62DFCE" : "#FF815C"
                        readonly property var history: !scopePicture.visible ? [] :
                            index ? page.sound.rightLines : page.sound.leftLines
                        Small {
                            anchors.right: parent.left
                            anchors.rightMargin: 18
                            anchors.verticalCenter: parent.verticalCenter
                            text: lane.index ? qsTr("R") : qsTr("L")
                            color: lane.ink
                        }
                        Repeater {
                            model: 11
                            Rectangle {
                                required property int index
                                x: index * lane.width / 10
                                width: 1; height: lane.height
                                color: page.trace; opacity: 0.05
                            }
                        }
                        Repeater {
                            model: 3
                            Rectangle {
                                required property int index
                                y: (index + 1) * lane.height / 4
                                height: 1; width: lane.width
                                color: index === 1 ? lane.ink : page.trace
                                opacity: index === 1 ? 0.18 : 0.045
                            }
                        }
                        Item {
                            id: lines
                            anchors.fill: parent
                            visible: !page.glows
                            Repeater {
                                model: 4
                                Trace {
                                    required property int index
                                    anchors.fill: parent
                                    ink: index ? lane.ink : Qt.lighter(lane.ink, 1.22)
                                    opacity: index ? 0.22 / index : 1
                                    lineWidth: index ? 2 : 3.2
                                    points: lane.history.length > index ? lane.history[index] : []
                                }
                            }
                        }
                        Glow { anchors.fill: lines; source: lines; shadowColor: lane.ink; shadowBlur: 0.44 }
                    }
                }
            }

            Experiment { index: 1; kind: SoundArt.Landscape }

            // 3: bars, with caps that wait and fall. Their frequency grid
            // has the same inset as the corresponding bars.
            Picture {
                index: 2
                id: barPicture
                FrequencyGrid { anchors.leftMargin: 40; anchors.rightMargin: 40 }
                Item {
                    id: bars
                    anchors.fill: parent
                    anchors.margins: 40
                    anchors.bottomMargin: 34
                    readonly property real slot: width / 48
                    readonly property var values: barPicture.visible ? page.sound.bars : []
                    readonly property var peaks: barPicture.visible ? page.sound.barPeaks : []
                    Repeater {
                        model: 48
                        Item {
                            required property int index
                            x: index * bars.slot
                            width: bars.slot
                            height: bars.height
                            readonly property real v: bars.values.length > index ? bars.values[index] : 0
                            readonly property real p: bars.peaks.length > index ? bars.peaks[index] : 0
                            Rectangle {
                                anchors.horizontalCenter: parent.horizontalCenter
                                width: parent.width * 0.55
                                radius: width / 2
                                height: Math.max(1, parent.height * parent.v)
                                y: parent.height - height
                                gradient: Gradient {
                                    GradientStop { position: 0; color: page.trace }
                                    GradientStop { position: 0.18; color: "#FFC1A5" }
                                    GradientStop { position: 1; color: Qt.alpha(page.halo, 0.16) }
                                }
                            }
                            Rectangle {
                                anchors.horizontalCenter: parent.horizontalCenter
                                width: parent.width * 0.55
                                height: 2
                                radius: 1
                                y: parent.height * (1 - parent.p) - 6
                                color: page.halo
                            }
                        }
                    }
                }
            }

            Picture {
                index: 3
                id: vuPicture
                readonly property var readings: visible ? page.sound.vu : []
                Row {
                    anchors.centerIn: parent
                    spacing: 60
                    id: dials
                    scale: Math.max(0.01, Math.min(parent.width / 1020, parent.height / 350))
                    VuMeter { magnification: dials.scale; label: qsTr("L"); value: vuPicture.readings.length ? vuPicture.readings[0] : -20 }
                    VuMeter { magnification: dials.scale; label: qsTr("R"); value: vuPicture.readings.length ? vuPicture.readings[1] : -20 }
                }
            }

            // 5: levels, left above right: RMS solid, the peak lighter beyond it, the highest held
            // as a red line with its number.
            Picture {
                index: 4
                id: levelPicture
                readonly property var readings: visible ? page.sound.meters : []
                Item {
                    id: meters
                    anchors.centerIn: parent
                    width: parent.width * 0.8
                    height: 190
                    readonly property real low: -60
                    function pos(db) { return Math.max(0, Math.min(1, (db - low) / -low)) * width }
                    Repeater {
                        model: [-48, -36, -24, -18, -12, -6, -3, 0]
                        Item {
                            required property var modelData
                            x: meters.pos(modelData)
                            height: meters.height
                            Rectangle { width: 1; height: 150; color: page.trace; opacity: 0.08 }
                            Small { y: 160; anchors.horizontalCenter: parent.left; text: String(parent.modelData) }
                        }
                    }
                    Item {
                        id: meterBars
                        width: meters.width
                        height: 150
                        Repeater {
                            model: 2
                            Item {
                                required property int index
                                y: 20 + index * 70
                                width: meterBars.width
                                height: 40
                                readonly property real peak: levelPicture.readings.length ? levelPicture.readings[index] : -120
                                readonly property real rms: levelPicture.readings.length ? levelPicture.readings[2 + index] : -120
                                readonly property real hold: levelPicture.readings.length ? levelPicture.readings[4 + index] : -120
                                Rectangle { width: parent.width; height: parent.height; radius: 3; color: page.trace; opacity: 0.04 }
                                Rectangle { width: meters.pos(parent.peak); height: parent.height; radius: 3; color: page.trace; opacity: 0.35 }
                                Rectangle { width: meters.pos(parent.rms); height: parent.height; radius: 3; color: page.trace }
                                Rectangle { x: meters.pos(parent.hold) - 1; width: 2; height: parent.height + 8; y: -4; color: page.halo }
                            }
                        }
                    }
                    Repeater {
                        model: 2
                        Item {
                            required property int index
                            y: 20 + index * 70
                            readonly property real hold: levelPicture.readings.length ? levelPicture.readings[4 + index] : -120
                            Small { x: -36; height: 40; verticalAlignment: Text.AlignVCenter; text: parent.index === 0 ? qsTr("L") : qsTr("R"); font.pixelSize: 16 }
                            Small {
                                x: meters.width + 18
                                height: 40
                                verticalAlignment: Text.AlignVCenter
                                text: parent.hold <= -119 ? "–" : parent.hold.toLocaleString(Qt.locale(), "f", 1)
                                color: parent.hold > -0.05 ? page.halo : page.trace
                                font.pixelSize: 18
                            }
                        }
                    }
                }
            }

            // 6: a neon outline with fixed feet and crown. Each leg carries its own channel,
            // from bass at the foot through the midrange to a shared crown.
            Picture {
                index: 5
                id: markPicture
                readonly property var energy: visible ? page.sound.lights : [0, 0, 0, 0, 0, 0]
                readonly property real high: Math.max(energy[2], energy[5])
                // 0.6 of the beat: the whole of it moved the outline too much.
                readonly property real kick: visible ? 0.6 * page.sound.beat : 0
                readonly property color crown: Qt.tint(page.trace, Qt.alpha("#AD94FF",
                    high * Math.max(0, Math.min(1, (page.sound.tone - 0.32) * 2.5))))
                Item {
                    id: mark
                    anchors.centerIn: parent
                    readonly property real k: Math.min(parent.width / 380, parent.height / 300) * 0.72
                    width: 380 * k
                    height: 300 * k
                    function trace(values, middle) {
                        if (values.length < 2)
                            return [Qt.point(130 * k, middle * k), Qt.point(250 * k, middle * k)]
                        const pts = []
                        for (let i = 0; i < values.length; ++i)
                            pts.push(Qt.point((130 + 120 * i / (values.length - 1)) * k, (middle - values[i] * 22) * k))
                        return pts
                    }
                    Repeater {
                        model: 2
                        Shape {
                            id: leg
                            required property int index
                            anchors.fill: parent
                            preferredRendererType: Shape.CurveRenderer
                            readonly property string outline: index
                                ? "M190 0 H280 L380 300 H330 L243.333 40 H190"
                                : "M190 0 H100 L0 300 H50 L136.667 40 H190"
                            readonly property real bass: markPicture.energy[index * 3]
                            readonly property real mids: markPicture.energy[index * 3 + 1]
                            readonly property real treble: markPicture.energy[index * 3 + 2]
                            readonly property real drive: Math.max(bass, mids, treble)
                            // The analyser already smooths these levels. Keep
                            // the colour on the same clock as the waveform.
                            readonly property color tube: Qt.tint(page.trace, Qt.alpha(page.halo, drive * 0.92))
                            readonly property var wave: !markPicture.visible ? [] :
                                mark.trace(index ? page.sound.waveRight : page.sound.waveLeft, index ? 220 : 140)
                            property var lastWave: []
                            property var afterglow: []
                            onWaveChanged: {
                                afterglow = page.sound.leftLines.length > 1 ? lastWave : []
                                lastWave = wave
                            }
                            ShapePath {
                                fillGradient: LinearGradient {
                                    x1: 0; y1: mark.height; x2: 0; y2: 0
                                    GradientStop { position: 0; color: Qt.alpha("#FF7136", leg.bass * (0.65 + markPicture.kick * 0.3)) }
                                    GradientStop { position: 0.45; color: Qt.alpha("#FF4A32", leg.mids * 0.52) }
                                    GradientStop { position: 0.78; color: Qt.alpha(markPicture.crown, leg.treble * 0.42) }
                                    GradientStop { position: 1; color: Qt.alpha(markPicture.crown, markPicture.high * 0.85) }
                                }
                                strokeColor: Qt.alpha(leg.tube, 0.07 + 0.12 * leg.drive + 0.11 * markPicture.kick)
                                strokeWidth: 13
                                joinStyle: ShapePath.RoundJoin
                                capStyle: ShapePath.FlatCap
                                scale: Qt.size(mark.k, mark.k)
                                PathSvg { path: leg.outline }
                            }
                            // As the beat decays, a hot centre and a softer tail
                            // travel up each arch to the shoulder.
                            ShapePath {
                                strokeColor: "transparent"
                                fillGradient: LinearGradient {
                                    x1: 0; x2: 0
                                    y1: mark.height * (0.29 + Math.pow(markPicture.kick, 0.62))
                                    y2: y1 - mark.height * 0.46
                                    GradientStop { position: 0; color: "transparent" }
                                    GradientStop { position: 0.45; color: Qt.alpha("#FF792C", leg.bass * Math.sqrt(markPicture.kick) * 0.8) }
                                    GradientStop { position: 0.69; color: Qt.alpha("#FFF0BF", (0.5 + 0.5 * leg.bass) * Math.sqrt(markPicture.kick)) }
                                    GradientStop { position: 1; color: "transparent" }
                                }
                                scale: Qt.size(mark.k, mark.k)
                                PathSvg { path: leg.outline }
                            }
                            ShapePath {
                                fillColor: "transparent"
                                strokeColor: leg.tube
                                strokeWidth: 5.2
                                joinStyle: ShapePath.RoundJoin
                                capStyle: ShapePath.FlatCap
                                scale: Qt.size(mark.k, mark.k)
                                PathSvg { path: leg.outline }
                            }
                            ShapePath {
                                fillColor: "transparent"
                                strokeColor: Qt.alpha(page.trace, 0.68 + leg.drive * 0.32)
                                strokeWidth: 1.5
                                joinStyle: ShapePath.RoundJoin
                                capStyle: ShapePath.FlatCap
                                scale: Qt.size(mark.k, mark.k)
                                PathSvg { path: leg.outline }
                            }
                            ShapePath {
                                strokeColor: Qt.alpha("#FFAC81", 0.22)
                                strokeWidth: 1.8 * mark.k
                                fillColor: "transparent"
                                joinStyle: ShapePath.RoundJoin
                                capStyle: ShapePath.RoundCap
                                PathPolyline { path: leg.afterglow }
                            }
                            ShapePath {
                                strokeColor: Qt.alpha(page.halo, 0.25)
                                strokeWidth: 8 * mark.k
                                fillColor: "transparent"
                                joinStyle: ShapePath.RoundJoin
                                capStyle: ShapePath.RoundCap
                                PathPolyline { path: leg.wave }
                            }
                            ShapePath {
                                strokeColor: Qt.tint(page.halo, Qt.alpha("#FFE8BD", leg.drive * 0.65))
                                strokeWidth: Math.max(1.7, 2.1 * mark.k)
                                fillColor: "transparent"
                                joinStyle: ShapePath.RoundJoin
                                capStyle: ShapePath.RoundCap
                                PathPolyline { path: leg.wave }
                            }
                        }
                    }
                }
                // Keep the tube and waveform sharp. Only the diffuse light
                // behind them needs a blur, at a fixed, much lower resolution.
                ShaderEffectSource {
                    id: radiance
                    visible: false
                    sourceItem: page.glows && markPicture.visible ? mark : null
                    textureSize: Qt.size(304, 240)
                    width: 304
                    height: 240
                    smooth: true
                }
                MultiEffect {
                    anchors.centerIn: mark
                    visible: page.glows
                    z: -1
                    width: radiance.width
                    height: radiance.height
                    scale: mark.width / width
                    source: radiance
                    blurEnabled: true
                    blur: 0.78 + 0.2 * markPicture.kick
                    blurMax: 32
                    blurMultiplier: 0.65
                    brightness: 0.18 + 0.13 * markPicture.kick
                    opacity: 0.6 + 0.22 * page.sound.loud + 0.16 * markPicture.kick
                    autoPaddingEnabled: true
                }
            }

            // 7: an album sleeve and the two channels, sharing one frequency axis.
            // Every line stays on its side of the centre, even for mono recordings.
            Picture {
                index: 6
                id: sleeve
                Item {
                    visible: sleeve.visible && !page.sound.silent
                    anchors.centerIn: parent
                    width: Math.min(parent.width * 0.88, parent.height * 2.7)
                    height: Math.min(parent.height * 0.82, width * 0.45)
                    Cover {
                        id: jacket
                        width: parent.height
                        height: width
                        source: sleeve.visible ? playback.cover : ""
                        name: playback.albumTitle || playback.title
                    }
                    Column {
                        id: song
                        anchors.left: jacket.right
                        anchors.leftMargin: parent.width * 0.064
                        anchors.right: parent.right
                        y: (parent.height * 0.51 - height) / 2
                        spacing: parent.height * 0.018
                        Text {
                            width: parent.width
                            textFormat: Text.PlainText
                            text: playback.title
                            color: page.trace
                            font.pixelSize: Math.max(16, Math.floor(jacket.height * 0.093))
                            font.weight: Font.Medium
                            maximumLineCount: 2
                            wrapMode: Text.Wrap
                            elide: Text.ElideRight
                        }
                        Text {
                            width: parent.width
                            textFormat: Text.PlainText
                            text: playback.artist
                            visible: text.length > 0
                            color: "#D3D0C9"
                            font.pixelSize: Math.max(14, Math.floor(jacket.height * 0.055))
                            elide: Text.ElideRight
                        }
                        Text {
                            width: parent.width
                            textFormat: Text.PlainText
                            text: playback.albumTitle
                            visible: text.length > 0
                            color: "#ADA9AC"
                            font.pixelSize: Math.max(12, Math.floor(jacket.height * 0.042))
                            elide: Text.ElideRight
                        }
                    }
                    Item {
                        anchors.left: song.left
                        anchors.right: parent.right
                        anchors.bottom: parent.bottom
                        height: parent.height * 0.48
                        Rectangle { width: parent.width; height: 1; y: parent.height / 2; color: "#333237" }
                        Repeater {
                            model: 2
                            Item {
                                id: channel
                                required property int index
                                anchors.fill: parent
                                readonly property color ink: index ? "#62DFCE" : "#FF815C"
                                readonly property var points: !sleeve.visible ? [] : index ? page.sound.rightCurve : page.sound.leftCurve
                                Small {
                                    text: channel.index ? qsTr("R") : qsTr("L")
                                    color: channel.ink
                                    y: channel.height * (channel.index ? 0.76 : 0.24) - height / 2
                                }
                                Item {
                                    anchors.fill: parent
                                    anchors.leftMargin: 24
                                    // Narrow halos on both renderers, with the beat in the
                                    // halo only. The core stays legible at a constant width.
                                    Trace {
                                        anchors.fill: parent
                                        points: channel.points
                                        ink: channel.ink
                                        lineWidth: 22
                                        opacity: 0.08 + page.sound.beat * 0.08
                                    }
                                    Trace {
                                        anchors.fill: parent
                                        points: channel.points
                                        ink: channel.ink
                                        lineWidth: 9
                                        opacity: 0.24
                                    }
                                    Trace {
                                        anchors.fill: parent
                                        points: channel.points
                                        ink: Qt.lighter(channel.ink, 1.24)
                                        lineWidth: 4.2
                                    }
                                }
                            }
                        }
                    }
                }
            }

            // 8: the last eight seconds. Colour is strength at a given frequency.
            Picture {
                index: 7
                SpectralHistory {
                    id: plot
                    anchors.fill: parent
                    anchors.margins: 24
                    anchors.leftMargin: 68
                    anchors.bottomMargin: 42
                    Connections {
                        target: page.sound
                        // Keep the last eight seconds across picture changes. The
                        // hidden plot stores columns but needs no repaint until shown.
                        enabled: page.visible
                        function onSpectrumFrame(stretch, seconds, bands) {
                            plot.append(stretch, seconds, bands)
                        }
                    }
                    Repeater {
                        model: page.marks
                        Item {
                            required property var modelData
                            width: plot.width
                            y: plot.height - page.at(modelData, plot.height)
                            Small {
                                anchors.right: parent.left
                                anchors.rightMargin: 14
                                y: -height / 2
                                text: page.hzText(parent.modelData)
                            }
                            Rectangle { width: parent.width; height: 1; color: page.trace; opacity: 0.06 }
                        }
                    }
                    Repeater {
                        model: 4
                        Small {
                            required property int index
                            x: index * plot.width / 4
                            y: plot.height + 12
                            text: qsTr("−%1 s").arg(8 - index * 2)
                        }
                    }
                    Small { anchors.right: parent.right; y: plot.height + 12; text: qsTr("Now") }
                }
            }

            // 9: stereo phase. Centre information is upright, differences horizontal.
            Picture {
                id: phase
                index: 8
                Item {
                    id: dial
                    anchors.centerIn: parent
                    width: Math.max(0, Math.min(parent.width, parent.height) - 74)
                    height: width
                    // The scales are fixed. Repaint only when the dial changes size.
                    Canvas {
                        anchors.fill: parent
                        visible: phase.visible
                        onVisibleChanged: if (visible) requestPaint()
                        onWidthChanged: requestPaint()
                        onPaint: {
                            if (width <= 0) return
                            const g = getContext("2d")
                            g.reset()
                            g.translate(width / 2, height / 2)
                            const r = width / 2 - 2
                            if (r <= 0) return
                            const glass = g.createRadialGradient(0, -r * 0.25, 0, 0, 0, r)
                            glass.addColorStop(0, "#102728")
                            glass.addColorStop(0.82, "#091617")
                            glass.addColorStop(0.975, "#070e10")
                            glass.addColorStop(1, "#162628")
                            g.fillStyle = glass
                            g.beginPath(); g.arc(0, 0, r, 0, 2 * Math.PI); g.fill()
                            function ring(radius, ink) {
                                g.strokeStyle = ink
                                g.beginPath(); g.arc(0, 0, radius, 0, 2 * Math.PI); g.stroke()
                            }
                            function mark(x, y, x1, y1, ink) {
                                g.strokeStyle = ink
                                g.beginPath(); g.moveTo(x, y); g.lineTo(x1, y1); g.stroke()
                            }
                            for (let j = 1; j <= 3; ++j) ring(r * j / 4, "#203637")
                            ring(r * 0.936, "#294243")
                            ring(r, "#476361")
                            for (let i = 0; i < 144; ++i) {
                                const major = i % 18 === 0, centre = i % 36 === 0
                                if (major) {
                                    const ink = centre ? "#365253" : "#254142"
                                    mark(0, 0, 0, -0.935 * r, ink)
                                    for (let k = 1; k < 20; ++k) {
                                        const t = k % 5 === 0 ? 4 : 1.6
                                        mark(-t, -k * r / 20, t, -k * r / 20, "#4a6462")
                                    }
                                }
                                const length = major ? 0.056 : i % 6 === 0 ? 0.035 : 0.014
                                const ink = i === 126 ? "#FF815C" : i === 18 ? "#62DFCE" : "#c0dbcf"
                                g.lineWidth = major ? 2 : 1
                                mark(0, -0.99 * r, 0, -(0.99 - length) * r, major ? ink : "#54716d")
                                g.lineWidth = 1
                                g.rotate(Math.PI / 72)
                            }
                        }
                    }
                    Small { anchors.centerIn: parent; anchors.verticalCenterOffset: -dial.height / 2 - 17; text: qsTr("Mid") }
                    Small { anchors.centerIn: parent; anchors.horizontalCenterOffset: dial.width / 2 + 23; text: qsTr("Side") }
                    Small {
                        x: dial.width * 0.1464 - 15 - width / 2; y: dial.height * 0.1464 - 15 - height / 2
                        text: qsTr("L"); color: "#FF815C"
                    }
                    Small {
                        x: dial.width * 0.8536 + 15 - width / 2; y: dial.height * 0.1464 - 15 - height / 2
                        text: qsTr("R"); color: "#62DFCE"
                    }
                    Vectorscope {
                        anchors.fill: parent
                        sound: phase.visible ? page.sound : null
                    }
                }
            }

            Experiment { index: 9; kind: SoundArt.MagneticField }
            Experiment { index: 10; kind: SoundArt.NeonHarbour }

            // 12: each band where its balance puts it: bass low, treble high, left to right.
            Stereo {
                id: stage
                index: 11
                kind: StereoArt.Soundstage
                Repeater {
                    model: page.marks
                    Small {
                        required property var modelData
                        x: stage.art.x + stage.art.width * 0.06 - width
                        y: stage.art.y + stage.art.height * (0.95 - 0.9 * page.at(modelData, 1)) - height / 2
                        text: page.hzText(modelData)
                    }
                }
                Repeater {
                    model: [qsTr("L"), "−50", "0", "+50", qsTr("R")]
                    Small {
                        required property int index
                        required property string modelData
                        x: stage.art.x + stage.art.width * (0.08 + index * 0.21) - width / 2
                        y: stage.art.y + stage.art.height * 0.975 - height / 2
                        color: index === 0 ? "#FF815C" : index === 4 ? "#62DFCE" : page.faint
                        text: modelData
                    }
                }
            }
            // 13: a string for each band, low at the left; an attack sets it ringing.
            Stereo {
                id: strings
                index: 12
                kind: StereoArt.Resonance
                Repeater {
                    model: [50, 200, 1000, 5000]
                    Small {
                        required property var modelData
                        x: strings.art.x + page.at(modelData, strings.art.width) - width / 2
                        y: strings.art.y + strings.art.height * 0.93
                        text: page.hzText(modelData)
                    }
                }
            }
            // 14: every note in its place, C at the top, an octave a turn; held chords as shapes.
            Stereo {
                id: stars
                index: 13
                kind: StereoArt.Constellation
                Repeater {
                    // The white keys' names, outside the spiral at their places round it.
                    model: [[0, qsTr("C")], [2, qsTr("D")], [4, qsTr("E")], [5, qsTr("F")], [7, qsTr("G")],
                            [9, qsTr("A")], [11, qsTr("B", "the note")]]
                    Small {
                        required property var modelData
                        readonly property real angle: modelData[0] * Math.PI / 6
                        x: stars.art.x + stars.art.width / 2 + Math.sin(angle) * stars.art.height * 0.48 - width / 2
                        y: stars.art.y + stars.art.height / 2 - Math.cos(angle) * stars.art.height * 0.48 - height / 2
                        text: modelData[1]
                        color: "#D0D6E4"
                        font.pixelSize: Math.max(12, Math.min(20, stars.art.height * 0.026))
                    }
                }
            }
            // 15: the stereo spectrum in the grooves of a stationary record.
            Stereo {
                index: 14
                kind: StereoArt.Vinyl
            }
        }
    }
}
