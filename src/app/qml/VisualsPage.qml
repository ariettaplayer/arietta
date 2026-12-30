// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Effects
import QtQuick.Layouts
import QtQuick.Shapes

// Pictures of what is heard. Each uses the audio at the output (playback.sound,
// sound_pictures.h), at the moment being heard. Whether they may flash with it is the
// listener's to say, once for all of them. The picture is on a dark ground in both looks, as a
// screen is; the choices above it follow the look. The arrows choose, F (or the
// button) fills the screen with it and Escape comes back.
Item {
    id: page
    readonly property string heading: qsTr("Visuals")
    readonly property bool keepsItsSize: true               // whatever is said below it (Main.qml)
    property real covered: 0                                // how much of its foot that lies over
    // In the order of the buttons, each with the ID it is saved, and known on this page, by.
    readonly property var names: [qsTr("Oscilloscope"), qsTr("Spectral landscape"), qsTr("Spectrum bars"),
                                  qsTr("VU meters"), qsTr("Levels"), qsTr("Spectrogram"), qsTr("Resonance"),
                                  qsTr("Arietta"), qsTr("Album"), qsTr("Vinyl"),
                                  qsTr("Vectorscope"), qsTr("Soundstage"),
                                  qsTr("Constellation"), qsTr("Neon Harbour"), qsTr("Neon Boulevard")]
    // Persist the original IDs even when the buttons move. Retired views open Landscape.
    readonly property var ids: [0, 11, 2, 3, 4, 7, 17, 5, 6, 20, 8, 16, 19, 22, 32]
    property int mode: {
        const id = playback.setting("visual", 0)
        const saved = ids.indexOf(id === 31 ? 8 : id)            // (31: the vectorscope in a ball, which there was for a while)
        return saved < 0 ? 1 : saved
    }
    onModeChanged: playback.setSetting("visual", ids[mode])
    // Music that goes off and on several times a second makes a picture that follows it closely flash more than people
    // with photosensitive epilepsy can be expected to bear (measured: tests/flash_check.h). So it is asked, before
    // anything moves, whether the pictures may: "fast" (lively, nothing held back) or "calm" (within the limit of
    // WCAG 2.2). It holds for all of them, here and in the window of their own. The button for it is above the picture (Main.qml), where
    // it covers nothing; K does the same on the whole screen and in the window of their own, and asks first where they may flash then.
    readonly property bool lively: sound.pace === "fast"
    readonly property bool asks: sound.pace === ""
    Component.onCompleted: {
        const kept = playback.setting("flicker", "")
        if (kept === "fast" || kept === "calm") sound.pace = kept
    }
    function setPace(how) {
        sound.pace = how
        playback.setSetting("flicker", how)
    }
    function switchPace() {
        if (lively) setPace("calm")
        else sound.pace = ""                  // (what is kept stays until it is answered)
    }
    readonly property var sound: playback.sound
    // Glow needs the graphics card: with Qt's software renderer the lines are drawn as they are.
    readonly property bool glows: !compact && GraphicsInfo.api !== GraphicsInfo.Software
    // Where there is one, some pictures are drawn by it altogether.
    readonly property bool card: GraphicsInfo.api !== GraphicsInfo.Software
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
        active: page.visible && !page.asks && page.Window.window?.visible === true && page.Window.visibility !== Window.Minimized
        sourceComponent: QtObject {
            Component.onCompleted: page.sound.look(true, page.compact)
            Component.onDestruction: page.sound.look(false, page.compact)
        }
    }

    function choose(m) { mode = (m + names.length) % names.length }
    function open(id) { mode = ids.indexOf(id) }
    component PictureKey: Shortcut { enabled: page.visible && (!page.compact || page.Window.contentItem?.activeFocus === true) }
    // The figures in the order of the buttons.
    PictureKey { sequence: "1"; onActivated: page.choose(0) }
    PictureKey { sequence: "2"; onActivated: page.choose(1) }
    PictureKey { sequence: "3"; onActivated: page.choose(2) }
    PictureKey { sequence: "4"; onActivated: page.choose(3) }
    PictureKey { sequence: "5"; onActivated: page.choose(4) }
    PictureKey { sequence: "6"; onActivated: page.choose(5) }
    PictureKey { sequence: "7"; onActivated: page.choose(6) }
    PictureKey { sequence: "8"; onActivated: page.choose(7) }
    PictureKey { sequence: "9"; onActivated: page.choose(8) }
    PictureKey { sequence: "L"; onActivated: page.open(11) }
    PictureKey { sequence: "X"; onActivated: page.open(8) }
    PictureKey { sequence: "N"; onActivated: page.open(22) }
    PictureKey { sequence: "B"; onActivated: page.open(32) }
    PictureKey { sequence: "S"; onActivated: page.open(16) }
    PictureKey { sequence: "R"; onActivated: page.open(17) }
    PictureKey { sequence: "C"; onActivated: page.open(19) }
    PictureKey { sequence: "V"; onActivated: page.open(20) }
    PictureKey { sequence: "Left"; onActivated: page.choose(page.mode - 1) }
    PictureKey { sequence: "Right"; onActivated: page.choose(page.mode + 1) }
    PictureKey { sequence: "F"; onActivated: page.wholeScreenAsked() }
    PictureKey { sequence: "K"; onActivated: page.switchPace() }

    // Where a frequency lies across (or up) a length: 20 Hz to 20 kHz.
    function at(hz, length) { return Math.log(hz / 20) / Math.log(1000) * length }
    // The same in the pictures that go as high as the file does (sound_pictures.h: `top`).
    function high(hz, length) { return Math.log(hz / 20) / Math.log(sound.top / 20) * length }
    readonly property var marks: [50, 100, 200, 500, 1000, 2000, 5000, 10000, 20000, 30000, 40000].filter(hz => hz <= sound.top)
    // Hearing ends about there: that line is a little clearer than the others.
    readonly property int heard: 20000
    // Those of them whose numbers have room, each `room` from the next, on a scale of that length.
    function numbered(length, room) {
        const chosen = []
        for (const hz of [1000, 100, 10000, 20000, 40000, 50, 200, 500, 2000, 5000, 30000])
            if (hz <= sound.top && chosen.every(other => Math.abs(high(hz, length) - high(other, length)) >= room)) chosen.push(hz)
        return chosen
    }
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
    component NoCard: Small {
        anchors.centerIn: parent
        width: Math.min(parent.width - 24, 480)
        horizontalAlignment: Text.AlignHCenter
        wrapMode: Text.Wrap
        Accessible.ignored: false
        Accessible.role: Accessible.StaticText
        Accessible.name: text
        text: qsTr("This picture needs a graphics card that Arietta can draw with, and there is none here.")
    }
    component Picture: Item {
        property int saved       // its ID
        anchors.fill: parent
        opacity: page.ids[page.mode] === saved ? 1 : 0
        visible: opacity > 0 && !page.asks
        Behavior on opacity { NumberAnimation { duration: 350; easing.type: Easing.InOutQuad } }
    }
    // One drawn on the graphics card (light_view.h), made only while it is in view.
    component Light: Loader {
        id: light
        required property int kind
        property bool seen: true
        property var art: null
        readonly property bool works: item?.works !== false
        anchors.fill: parent
        active: seen && GraphicsInfo.api !== GraphicsInfo.Software
        visible: works
        sourceComponent: LightView {
            id: shining
            picture: light.kind
            sound: page.sound
            art: light.art
            Component.onCompleted: capture()
            Connections { target: page.sound; enabled: light.works; function onChanged() { shining.capture() } }
        }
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
        readonly property var drawn: picture.item
        property int light: -1              // as the graphics card draws it, by what is worked out for the painted one (light_view.h)
        readonly property bool lit: light >= 0 && GraphicsInfo.api !== GraphicsInfo.Software && lamp.works
        Light { id: lamp; kind: stereo.light; seen: stereo.visible && stereo.light >= 0; art: picture.item }
        Item {
            id: frame
            anchors.centerIn: parent
            readonly property bool disc: stereo.kind === StereoArt.Vinyl || stereo.kind === StereoArt.Constellation
            width: Math.min(parent.width, parent.height * (disc ? 1 : 16 / 9))
            height: disc ? width : width * 9 / 16
            Loader {
                id: picture
                anchors.fill: parent
                active: stereo.visible
                visible: !stereo.lit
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
        id: grid
        anchors.fill: parent
        readonly property var numbers: page.numbered(width, 32)
        Repeater {
            model: page.marks
            Item {
                required property var modelData
                x: page.high(modelData, grid.width)
                height: parent.height
                Rectangle { width: 1; height: parent.height - 28; color: page.trace; opacity: modelData === page.heard ? 0.18 : 0.06 }
                Small {
                    visible: grid.numbers.includes(parent.modelData)
                    y: parent.height - 22
                    anchors.horizontalCenter: parent.left
                    text: page.hzText(parent.modelData)
                }
            }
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
                enabled: !page.asks
                onDoubleTapped: page.wholeScreenAsked()
            }
            HoverHandler {
                enabled: page.wholeScreen && !page.asks
                cursorShape: Qt.BlankCursor
            }
            Layout.fillWidth: true
            Layout.fillHeight: true
            color: page.ground
            clip: true
            Accessible.role: Accessible.Graphic
            Accessible.name: page.names[page.mode]
            Accessible.description: qsTr("A picture of what is heard. Use the arrow keys to change it.")

            Binding { target: page.sound; property: "screen"; value: Qt.size(screen.width, screen.height); when: screen.visible && screen.width > 0 }
            Binding { target: page.sound; property: "card"; value: page.card; when: screen.visible }

            // Nothing is heard: say so, quietly. (Not over the words that say why there is no picture at all.)
            Small {
                anchors.centerIn: parent
                visible: page.sound.silent && !page.asks && !noAvenue.visible
                text: qsTr("Nothing is playing")
                font.pixelSize: 14
                z: 2
            }

            // Asked once, before anything moves.
            Rectangle {
                objectName: "paceQuestion"
                anchors.fill: parent
                anchors.bottomMargin: page.covered
                z: 3
                visible: page.asks
                color: page.ground
                Column {
                    anchors.centerIn: parent
                    width: Math.min(parent.width - 32, 620)
                    spacing: page.compact ? 10 : 18
                    Small {
                        visible: !page.compact
                        width: parent.width
                        horizontalAlignment: Text.AlignHCenter
                        wrapMode: Text.Wrap
                        color: page.trace
                        font.pixelSize: 22
                        text: qsTr("May the pictures flash?")
                        Accessible.ignored: false
                        Accessible.role: Accessible.Heading
                        Accessible.name: text
                    }
                    Small {
                        width: parent.width
                        horizontalAlignment: Text.AlignHCenter
                        wrapMode: Text.Wrap
                        lineHeight: page.compact ? 1 : 1.2
                        color: "#D9D4CC"
                        font.pixelSize: page.compact ? 12 : 15
                        text: qsTr("They follow the music closely, and with some music they then flash many times a second. That can trigger seizures in people with photosensitive epilepsy, even in some who never had one before.")
                        Accessible.ignored: false
                        Accessible.role: Accessible.StaticText
                        Accessible.name: text
                    }
                    Flow {
                        anchors.horizontalCenter: parent.horizontalCenter
                        readonly property real both: livelyAnswer.width + calmAnswer.width + spacing
                        width: both <= parent.width ? both : Math.max(livelyAnswer.width, calmAnswer.width)
                        spacing: 10
                        TextButton {
                            id: livelyAnswer
                            objectName: "livelyAnswer"
                            text: qsTr("Lively (may flash)")
                            onClicked: page.setPace("fast")
                        }
                        TextButton {
                            id: calmAnswer
                            objectName: "calmAnswer"
                            text: qsTr("Calm")
                            tip: qsTr("Holds the pictures back wherever they would flash too often.")
                            onClicked: page.setPace("calm")
                        }
                    }
                    Small {
                        visible: !page.compact
                        width: parent.width
                        horizontalAlignment: Text.AlignHCenter
                        wrapMode: Text.Wrap
                        text: qsTr("It can be changed at any time, with the button above the picture or the K key.")
                        Accessible.ignored: false
                        Accessible.role: Accessible.StaticText
                        Accessible.name: text
                    }
                }
            }

            // Both channels at the same instant, on the same scale.
            Picture {
                saved: 0
                id: scopePicture
                Loader {
                    anchors.fill: parent
                    active: scopePicture.visible && page.card
                    sourceComponent: ScopeLines { sound: page.sound }
                }
                Repeater {
                    model: page.card ? 0 : 2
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

            // The last seconds as a land of light, what is heard now in front. As SoundArt paints it where there is no graphics
            // card. (The scale of the frontmost line is a tenth above the foot, as wide as landscape_light.h says, or sound_art.cpp.)
            Picture {
                id: land
                saved: 11
                readonly property bool possible: GraphicsInfo.api !== GraphicsInfo.Software && plain.works
                readonly property real wide: possible ? 0.84 : 0.94
                readonly property real foot: possible ? 0.5 + 0.4 * Math.min(1, width / Math.max(1, height)) : 0.90
                readonly property var numbers: visible ? page.numbered(width * wide, 32) : []
                Light { id: plain; kind: LightView.Landscape; seen: land.visible }
                Experiment { saved: 11; kind: SoundArt.Landscape; visible: opacity > 0 && !page.asks && !land.possible }
                Repeater {
                    model: land.visible ? page.marks : []
                    Item {
                        required property int modelData
                        x: land.width * (0.5 - land.wide / 2) + page.high(modelData, land.width * land.wide)
                        y: land.height * land.foot
                        // (In the smallest window there is no room for the number under its line: it takes the line's place.)
                        readonly property real under: Math.min(14, land.height - y - number.height - 1)
                        Rectangle { visible: parent.under >= 9; x: -0.5; y: 3; width: 1; height: parent.modelData === page.heard ? 9 : 5; color: page.trace; opacity: parent.modelData === page.heard ? 0.6 : 0.25 }
                        Small {
                            id: number
                            visible: land.numbers.includes(parent.modelData)
                            y: parent.under
                            anchors.horizontalCenter: parent.left
                            text: page.hzText(parent.modelData)
                        }
                    }
                }
            }

            // Bars, with caps that wait and fall. Their frequency grid
            // has the same inset as the corresponding bars.
            Picture {
                saved: 2
                id: barPicture
                Loader {
                    anchors.fill: parent
                    active: barPicture.visible && page.card
                    sourceComponent: TubeBars { sound: page.sound; marks: page.marks; heard: page.heard }
                }
                FrequencyGrid { visible: !page.card; anchors.leftMargin: 40; anchors.rightMargin: 40 }
                Item {
                    id: bars
                    visible: !page.card
                    anchors.fill: parent
                    anchors.margins: 40
                    anchors.bottomMargin: 34
                    readonly property real slot: width / 48
                    readonly property var values: barPicture.visible && visible ? page.sound.bars : []
                    readonly property var peaks: barPicture.visible && visible ? page.sound.barPeaks : []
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
                saved: 3
                id: vuPicture
                readonly property var readings: visible ? page.sound.vu : []
                readonly property var peaks: visible ? page.sound.meters : []
                Loader {
                    anchors.fill: parent
                    active: vuPicture.visible && page.card
                    sourceComponent: VuMeters { values: vuPicture.readings; peaks: vuPicture.peaks }
                }
                Loader {
                    anchors.centerIn: parent
                    active: vuPicture.visible && !page.card
                    scale: Math.max(0.01, Math.min(parent.width / 990, parent.height / 370))
                    sourceComponent: Row {
                        id: dials
                        readonly property real magnification: parent.scale
                        VuDial { magnification: dials.magnification; label: qsTr("L"); value: vuPicture.readings.length ? vuPicture.readings[0] : -20; peak: vuPicture.peaks.length ? vuPicture.peaks[0] : -120 }
                        VuDial { magnification: dials.magnification; label: qsTr("R"); value: vuPicture.readings.length ? vuPicture.readings[1] : -20; peak: vuPicture.peaks.length ? vuPicture.peaks[1] : -120 }
                    }
                }
            }

            // Levels, left above right: RMS solid, the peak lighter beyond it, the highest held as a red
            // line with its number. Below, how loud it is to the ear, and how that went in the last minute.
            Picture {
                saved: 4
                id: levelPicture
                readonly property var readings: visible ? page.sound.meters : []
                readonly property real lufs: visible ? page.sound.lufs : -120
                readonly property color sea: "#62DFCE"
                readonly property var minute: visible ? page.sound.minute : []          // a reading each quarter of a second
                // What a screen reader reads: once a second, not at every step of the bars.
                Item {
                    id: said
                    objectName: "levelsSaid"
                    anchors.fill: parent
                    property string words
                    function value(v, least) { return v > least ? v.toLocaleString(Qt.locale(), "f", 1) : "–" }
                    function say() {
                        const r = levelPicture.readings
                        words = [qsTr("Peak, left: %1 dB").arg(value(r.length ? r[4] : -120, -119)), qsTr("Peak, right: %1 dB").arg(value(r.length ? r[5] : -120, -119)),
                                 qsTr("Loudness, the last 3 seconds: %1 LUFS").arg(value(levelPicture.lufs, -70))].join("; ")
                    }
                    Timer { interval: 1000; repeat: true; triggeredOnStart: true; running: levelPicture.visible; onTriggered: said.say() }
                    Accessible.role: Accessible.StaticText
                    Accessible.name: words
                }
                Item {
                    id: meters
                    anchors.centerIn: parent
                    readonly property real unit: Math.max(11, Math.min(40, parent.height / 17.5, parent.width / 36))
                    width: Math.min(parent.width - unit * 9, unit * 44)
                    height: unit * 14.6
                    readonly property real low: -60
                    function pos(db) { return Math.max(0, Math.min(1, (db - low) / -low)) * width }
                    // The scale stands between the two channels.
                    Repeater {
                        model: 61
                        Rectangle {
                            required property int index
                            readonly property int db: index - 60
                            readonly property bool named: db % 12 === 0 || db === -6 || db === -3 || db === -18
                            visible: named || db % 3 === 0 || db > -12
                            x: meters.pos(db) - width / 2
                            y: meters.unit * 3.05
                            width: named ? 1.5 : 1
                            height: meters.unit * (named ? 0.34 : 0.2)
                            color: db > -3 ? page.halo : page.trace
                            opacity: named ? 0.55 : 0.25
                            Small {
                                visible: parent.named
                                anchors.horizontalCenter: parent.horizontalCenter
                                y: meters.unit * 0.42
                                text: String(parent.db)
                                color: parent.db > -3 ? page.halo : page.trace
                                font.pixelSize: Math.max(11, meters.unit * 0.55)
                            }
                        }
                    }
                    Repeater {
                        model: 2
                        Item {
                            id: bar
                            required property int index
                            y: meters.unit * (0.2 + index * 4.2)
                            width: meters.width
                            height: meters.unit * 2.5
                            readonly property real peak: levelPicture.readings.length ? levelPicture.readings[index] : -120
                            readonly property real rms: levelPicture.readings.length ? levelPicture.readings[2 + index] : -120
                            readonly property real hold: levelPicture.readings.length ? levelPicture.readings[4 + index] : -120
                            readonly property real corner: 5
                            // Of glass where there is a graphics card, else drawn.
                            Loader {
                                active: levelPicture.visible && page.card
                                sourceComponent: GlassTube {
                                    wide: meters.width; high: bar.height
                                    lit: meters.pos(bar.rms); peak: meters.pos(bar.peak); hold: bar.hold > -60 ? meters.pos(bar.hold) : -1
                                    glow: bar.index ? "#B2EDEA" : "#FDEED7"; tinge: bar.index ? "#9BE8F2" : "#FFE2C6"
                                }
                            }
                            Rectangle { visible: !page.card; anchors.fill: parent; radius: bar.corner; color: "#0C0C0F"; border.width: 1; border.color: Qt.alpha(page.trace, 0.10) }
                            // Paper, warmer towards full scale: the peak faint, the RMS over it.
                            Repeater {
                                model: page.card ? 0 : 2
                                Item {
                                    id: fill
                                    required property int index
                                    width: meters.pos(index ? bar.rms : bar.peak); height: bar.height; clip: true
                                    Rectangle {
                                        width: meters.width; height: parent.height; radius: bar.corner
                                        opacity: fill.index ? 1 : 0.26
                                        gradient: Gradient {
                                            orientation: Gradient.Horizontal
                                            GradientStop { position: 0; color: "#5E5A58" }
                                            GradientStop { position: 0.45; color: "#C9C3BA" }
                                            GradientStop { position: 0.70; color: "#F3EFE7" }
                                            GradientStop { position: 0.88; color: "#FFB294" }
                                            GradientStop { position: 0.97; color: "#FF6A45" }
                                            GradientStop { position: 1; color: "#FF4A28" }
                                        }
                                    }
                                }
                            }
                            // Rounded like a tube: light above, shade below.
                            Rectangle {
                                visible: !page.card
                                width: meters.pos(bar.peak); height: parent.height; radius: bar.corner
                                gradient: Gradient {
                                    GradientStop { position: 0; color: "#30FFFFFF" }
                                    GradientStop { position: 0.35; color: "#00FFFFFF" }
                                    GradientStop { position: 0.6; color: "#00000000" }
                                    GradientStop { position: 1; color: "#60000000" }
                                }
                            }
                            // The light at the peak's end, and the highest of the last seconds.
                            Rectangle { x: meters.pos(bar.peak) - width; width: 2; height: parent.height; color: page.trace; opacity: 0.75; visible: !page.card && x > 2 }
                            Rectangle { x: meters.pos(bar.hold) - 5; width: 10; height: parent.height + 12; y: -6; radius: 5; color: page.halo; opacity: 0.18; visible: !page.card && bar.hold > -60 }
                            Rectangle { x: meters.pos(bar.hold) - 1.25; width: 2.5; height: parent.height + 8; y: -4; radius: 1.2; color: page.halo; visible: !page.card && bar.hold > -60 }
                            Small {
                                anchors.right: parent.left; anchors.rightMargin: meters.unit * 0.7
                                height: parent.height; verticalAlignment: Text.AlignVCenter
                                text: bar.index === 0 ? qsTr("L") : qsTr("R"); color: bar.index === 0 ? "#FF815C" : levelPicture.sea
                                font.pixelSize: meters.unit * 1.05
                            }
                            Column {
                                x: meters.width + meters.unit * 0.8
                                anchors.verticalCenter: parent.verticalCenter
                                Small {
                                    text: bar.hold <= -119 ? "–" : bar.hold.toLocaleString(Qt.locale(), "f", 1)
                                    color: bar.hold > -0.05 ? page.halo : page.trace
                                    font.pixelSize: meters.unit * 1.15
                                }
                                Small {
                                    // (As wide as what is free beside the bars, on two lines where that is too little. In the smallest
                                    // window the number stands alone.)
                                    visible: lineCount < 3
                                    width: (levelPicture.width - meters.width) / 2 - meters.unit * 1.1; wrapMode: Text.Wrap
                                    text: qsTr("peak, dB"); font.pixelSize: Math.max(10, meters.unit * 0.5)
                                }
                            }
                        }
                    }
                    // How loud it is to the ear.
                    Item {
                        id: ear
                        y: meters.unit * 8.7
                        width: meters.width + meters.unit * 3.2
                        height: meters.unit * 5.4
                        readonly property bool heard: levelPicture.lufs > -70
                        Column {
                            id: number
                            width: meters.unit * 9
                            anchors.verticalCenter: parent.verticalCenter
                            spacing: meters.unit * 0.1
                            Row {
                                spacing: meters.unit * 0.4
                                Small {
                                    id: figure
                                    text: ear.heard ? levelPicture.lufs.toLocaleString(Qt.locale(), "f", 1) : "–"
                                    color: page.card ? "#8DF3EE" : levelPicture.sea
                                    font.pixelSize: meters.unit * 2.7
                                    layer.enabled: page.card         // (its light)
                                    layer.effect: MultiEffect {
                                        shadowEnabled: true; shadowColor: levelPicture.sea; shadowOpacity: 0.62; shadowBlur: 1
                                        blurMax: 32; shadowHorizontalOffset: 0; shadowVerticalOffset: 0
                                    }
                                }
                                Small { anchors.baseline: figure.baseline; text: "LUFS"; color: levelPicture.sea; opacity: 0.75; font.pixelSize: meters.unit * 0.85 }
                            }
                            Small {
                                width: parent.width; wrapMode: Text.WordWrap
                                text: qsTr("Loudness, the last 3 seconds")
                                font.pixelSize: Math.max(11, meters.unit * 0.55)
                            }
                        }
                        // The last minute lies behind a pane of glass.
                        component Pane: Loader {
                            property bool over: false
                            active: levelPicture.visible && page.card
                            readonly property real before: Math.max(meters.unit * 1.45, 36)      // (room for the figures)
                            x: past.x - before
                            y: -meters.unit * 0.40
                            width: past.width + before + meters.unit * 0.8
                            height: Math.max(meters.unit * 6.2, meters.unit * 0.4 + past.height + 10 + 1.5 * Math.max(10, meters.unit * 0.48))
                            sourceComponent: GlassPane { corner: meters.unit * 0.35; over: parent.over ? 1 : 0 }
                        }
                        Pane { }
                        Item {
                            id: past
                            x: meters.unit * 11.4
                            width: parent.width - x
                            height: parent.height - meters.unit * 0.8
                            readonly property real loudest: -4
                            readonly property real softest: -40
                            function high(v) { return Math.max(0, Math.min(1, (loudest - v) / (loudest - softest))) * height }
                            // In pieces, where part of the minute was not looked at.
                            readonly property var lines: {
                                const m = levelPicture.minute, pieces = []
                                let piece = []
                                for (let i = 0; i <= m.length; ++i) {
                                    if (i < m.length && !isNaN(m[i])) piece.push(Qt.point(width * (1 - (m.length - 1 - i) / 240), high(m[i])))
                                    else {
                                        if (piece.length > 1) pieces.push(piece)
                                        piece = []
                                    }
                                }
                                return pieces
                            }
                            readonly property real last: levelPicture.minute.length ? levelPicture.minute[levelPicture.minute.length - 1] : NaN
                            Repeater {
                                model: [-9, -14, -23, -32]
                                Item {
                                    required property int modelData
                                    y: past.high(modelData)
                                    width: past.width
                                    Rectangle { width: parent.width; height: 1; color: page.trace; opacity: 0.09 }
                                    // (The first two lie close together: in the smallest window the second is named alone.)
                                    Small { visible: parent.modelData !== -9 || past.high(-14) - past.high(-9) > height * 0.7; anchors.right: parent.left; anchors.rightMargin: 8; anchors.verticalCenter: parent.top; text: String(parent.modelData); font.pixelSize: Math.max(10, meters.unit * 0.48) }
                                }
                            }
                            Shape {
                                anchors.fill: parent
                                visible: past.lines.length > 0
                                preferredRendererType: Shape.CurveRenderer
                                ShapePath {
                                    strokeColor: "transparent"
                                    fillGradient: LinearGradient {
                                        y1: 0; y2: past.height
                                        GradientStop { position: 0; color: Qt.alpha(levelPicture.sea, 0.42) }
                                        GradientStop { position: 1; color: Qt.alpha(levelPicture.sea, 0.02) }
                                    }
                                    PathMultiline {
                                        paths: past.lines.map(l => [Qt.point(l[0].x, past.height + 2)].concat(l, [Qt.point(l[l.length - 1].x, past.height + 2)]))
                                    }
                                }
                                ShapePath {
                                    strokeColor: levelPicture.sea
                                    strokeWidth: 2
                                    fillColor: "transparent"
                                    joinStyle: ShapePath.RoundJoin
                                    PathMultiline { paths: past.lines }
                                }
                            }
                            Rectangle {
                                visible: past.lines.length > 0 && !isNaN(past.last) && ear.heard
                                width: 9; height: 9; radius: 4.5; color: levelPicture.sea
                                x: past.width - 4.5; y: isNaN(past.last) ? 0 : past.high(past.last) - 4.5
                            }
                            Small { y: past.height + 6; text: qsTr("a minute ago"); font.pixelSize: Math.max(10, meters.unit * 0.48) }
                            Small { y: past.height + 6; anchors.right: parent.right; text: qsTr("Now"); font.pixelSize: Math.max(10, meters.unit * 0.48) }
                        }
                        Pane { over: true }
                    }
                }
            }

            // A neon outline with fixed feet and crown. Each leg carries its own channel,
            // from bass at the foot through the midrange to a shared crown.
            Picture {
                saved: 5
                id: markPicture
                // The mark as a lamp of glass; as a drawn outline where there is no graphics card.
                readonly property bool possible: GraphicsInfo.api !== GraphicsInfo.Software && glassLamp.item?.works !== false
                Loader {
                    id: glassLamp
                    anchors.fill: parent
                    active: markPicture.visible && GraphicsInfo.api !== GraphicsInfo.Software
                    visible: markPicture.possible
                    sourceComponent: CityView {
                        id: lampView
                        place: 2
                        sound: page.sound
                        Component.onCompleted: capture()
                        Connections { target: page.sound; function onChanged() { lampView.capture() } }
                    }
                }
                readonly property var energy: visible && !possible ? page.sound.lights : [0, 0, 0, 0, 0, 0]
                readonly property real high: Math.max(energy[2], energy[5])
                // 0.6 of the beat: the whole of it moved the outline too much.
                readonly property real kick: visible && !possible ? 0.6 * page.sound.beat : 0
                readonly property color crown: Qt.tint(page.trace, Qt.alpha("#AD94FF",
                    high * Math.max(0, Math.min(1, (page.sound.tone - 0.32) * 2.5))))
                Item {
                    id: mark
                    visible: !markPicture.possible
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

            // An album sleeve and the two channels, sharing one frequency axis.
            // Every line stays on its side of the centre, even for mono recordings.
            Picture {
                saved: 6
                id: sleeve
                objectName: "sleeve"
                // The jacket is a large bright square: with songs of a few tenths of a second it went on and off with them, as often as
                // that. Calm, it changes once a second at most, whatever plays.
                property string cover
                property bool there: false
                property real since: 0
                readonly property var wanted: [playback.cover, page.sound.silent, page.lively]
                onWantedChanged: change()
                Component.onCompleted: change()
                function change() {
                    const is = !page.sound.silent
                    if (cover === playback.cover && there === is) return
                    const wait = page.lively ? 0 : since + 1000 - Date.now()
                    if (wait > 0) {
                        later.interval = Math.min(wait, 1000)
                        later.restart()
                        return
                    }
                    since = Date.now()
                    cover = playback.cover
                    there = is
                }
                Timer { id: later; onTriggered: sleeve.change() }
                // The cover itself, far out of focus and dark, is the ground.
                Item {
                    anchors.fill: parent
                    visible: page.glows && sleeve.cover.length > 0 && sleeve.there
                    Image {
                        id: cloth
                        anchors.fill: parent
                        visible: false
                        source: sleeve.visible ? sleeve.cover : ""
                        sourceSize: Qt.size(160, 160)
                        fillMode: Image.PreserveAspectCrop
                        asynchronous: true
                    }
                    ShaderEffectSource { id: small; visible: false; sourceItem: cloth; textureSize: Qt.size(160, 90); smooth: true }
                    MultiEffect {
                        anchors.fill: parent
                        source: small
                        autoPaddingEnabled: false
                        blurEnabled: true; blur: 1; blurMax: 64; blurMultiplier: 1.5
                        saturation: 0.1
                        opacity: cloth.status === Image.Ready ? page.card ? 0.27 : 0.36 : 0
                        Behavior on opacity { NumberAnimation { duration: 600 } }
                    }
                    Rectangle {                             // (darker where the words and the spectrum are)
                        anchors.fill: parent
                        visible: page.card
                        gradient: Gradient {
                            orientation: Gradient.Horizontal
                            GradientStop { position: 0.30; color: "#00000000" }
                            GradientStop { position: 0.62; color: "#70060709" }
                            GradientStop { position: 1; color: "#A0060709" }
                        }
                    }
                }
                Item {
                    visible: sleeve.visible && sleeve.there
                    anchors.centerIn: parent
                    width: Math.min(parent.width * 0.88, parent.height * 2.7)
                    height: Math.min(parent.height * 0.82, parent.height - (page.compact ? 0 : 88), width * 0.45)       // (room at the foot for what is said there)
                    readonly property bool shines: page.card && sleeve.cover.length > 0
                    Loader {                                // the light it throws
                        anchors.fill: jacket
                        active: sleeve.visible && parent.shines
                        sourceComponent: CoverHalo {
                            source: sleeve.cover
                            bright: 0.72 + 0.28 * page.sound.loud
                            Behavior on bright { SmoothedAnimation { velocity: 0.4 } }      // (never a flicker)
                        }
                    }
                    Repeater {                              // the shadow, where there is no light
                        model: parent.shines ? 0 : 12
                        Rectangle {
                            required property int index
                            anchors.fill: jacket
                            anchors.margins: -(12 - index) * jacket.height * 0.007
                            anchors.topMargin: jacket.height * 0.02
                            radius: (12 - index) * jacket.height * 0.007
                            color: "black"; opacity: 0.045
                        }
                    }
                    Cover {
                        id: jacket
                        width: parent.height
                        height: width
                        source: sleeve.visible ? sleeve.cover : ""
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
                            color: page.card ? "#FBFAF6" : page.trace
                            layer.enabled: page.card         // (its light)
                            layer.effect: MultiEffect {
                                shadowEnabled: true; shadowColor: "#DDF0EE"; shadowOpacity: 0.42; shadowBlur: 1
                                blurMax: 28; shadowHorizontalOffset: 0; shadowVerticalOffset: 0
                            }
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
                        // (Under the names. The numbers of the pitches have a row below it, and what says where in the song it is one below that.)
                        readonly property real tall: Math.max(10, jacket.height * 0.020)
                        readonly property real least: Math.max(parent.height * 0.48, song.y + song.height + 6)
                        readonly property bool numbered: !page.compact && parent.height - least - way.room > 60
                        anchors.bottomMargin: Math.max(parent.height * 0.10, way.room + (numbered ? tall * 1.5 : 0))
                        height: Math.max(0, parent.height - least - anchors.bottomMargin)
                        visible: height >= 20
                        id: spread
                        Loader {
                            anchors.fill: parent
                            active: sleeve.visible && page.card && spread.visible
                            sourceComponent: SpectrumContours {
                                sound: page.sound
                                named: spread.numbered ? [50, 200, 1000, 5000, 20000].map(hz => page.at(hz, spread.width - 24)) : []
                            }
                        }
                        Rectangle { visible: !page.card; x: 24; width: parent.width - 24; height: 1; y: parent.height / 2; color: page.trace; opacity: 0.22 }
                        Repeater {                          // the pitches, low to high
                            model: parent.numbered ? [50, 200, 1000, 5000, 20000] : []
                            Small {
                                required property var modelData
                                x: Math.min(24 + page.at(modelData, parent.width - 24) - width / 2, parent.width - width)
                                y: parent.height
                                text: page.hzText(modelData)
                                color: page.card ? "#A3A3A6" : "#8A878E"
                                font.pixelSize: parent.tall
                            }
                        }
                        Repeater {
                            model: 2
                            Item {
                                id: channel
                                required property int index
                                anchors.fill: parent
                                readonly property color ink: index ? "#62DFCE" : "#FF815C"
                                readonly property var points: !sleeve.visible || page.card ? [] : index ? page.sound.rightCurve : page.sound.leftCurve
                                Small {
                                    text: channel.index ? qsTr("R") : qsTr("L")
                                    color: page.card ? "#9A9A9E" : channel.ink
                                    font.pixelSize: page.card ? Math.max(12, spread.tall * 1.1) : 12
                                    y: channel.height * (channel.index ? 0.76 : 0.24) - height / 2
                                }
                                Item {
                                    visible: !page.card
                                    anchors.fill: parent
                                    anchors.leftMargin: 24
                                    // Filled to the middle, fading towards it.
                                    Shape {
                                        id: body
                                        anchors.fill: parent
                                        preferredRendererType: Shape.CurveRenderer
                                        transform: Scale { xScale: body.width / 1000; yScale: body.height / 500 }
                                        ShapePath {
                                            id: filled
                                            strokeColor: "transparent"
                                            fillGradient: LinearGradient {
                                                x1: 0; x2: 0; y1: channel.index ? 480 : 20; y2: 250
                                                GradientStop { position: 0; color: Qt.alpha(channel.ink, 0.62) }
                                                GradientStop { position: 1; color: Qt.alpha(channel.ink, 0.10) }
                                            }
                                            // (Closed a hair beyond the middle: where the curve lay on the line it was closed with, in
                                            // silence, Qt filled nothing at all.)
                                            readonly property real beyond: channel.index ? 248 : 252
                                            PathPolyline { path: channel.points.length ? [Qt.point(channel.points[0].x, filled.beyond), ...channel.points, Qt.point(channel.points[channel.points.length - 1].x, filled.beyond)] : [] }
                                        }
                                    }
                                    // A narrow halo, with the beat in it only. The core stays
                                    // legible at a constant width.
                                    Trace {
                                        anchors.fill: parent
                                        points: channel.points
                                        ink: channel.ink
                                        lineWidth: 14
                                        opacity: 0.08 + page.sound.beat * 0.08
                                    }
                                    Trace {
                                        anchors.fill: parent
                                        points: channel.points
                                        ink: channel.ink
                                        lineWidth: 6
                                        opacity: 0.20
                                    }
                                    Trace {
                                        anchors.fill: parent
                                        points: channel.points
                                        ink: Qt.lighter(channel.ink, 1.24)
                                        lineWidth: 2.4
                                    }
                                }
                            }
                        }
                    }
                    // Where in the song.
                    Item {
                        id: way
                        anchors.left: song.left
                        anchors.leftMargin: 24
                        anchors.right: parent.right
                        anchors.bottom: parent.bottom
                        height: page.card ? Math.max(2, Math.round(jacket.height * 0.0045)) : 2
                        visible: playback.duration > 0
                        readonly property real room: visible ? elapsed.height + 14 : 0
                        readonly property real part: playback.duration > 0 ? Math.max(0, Math.min(1, playback.position / playback.duration)) : 0
                        Rectangle { width: parent.width; height: parent.height; radius: height / 2; color: page.trace; opacity: 0.20 }
                        Rectangle { width: parent.width * way.part; height: parent.height; radius: height / 2; color: page.trace; opacity: 0.9 }
                        Rectangle { x: parent.width * way.part - width / 2; y: (parent.height - height) / 2; width: parent.height * 1.5 + 5; height: width; radius: width / 2; color: page.trace }
                        Small { id: elapsed; anchors.bottom: parent.top; anchors.bottomMargin: 6; color: "#ADA9AC"; text: library.timeText(playback.position); font.pixelSize: Math.max(11, jacket.height * 0.034) }
                        Small { anchors.bottom: parent.top; anchors.bottomMargin: 6; anchors.right: parent.right; color: "#ADA9AC"; text: library.timeText(playback.duration); font.pixelSize: Math.max(11, jacket.height * 0.034) }
                    }
                }
            }

            // The last eight seconds of each channel, the left one above. Colour is strength at a given frequency.
            Picture {
                saved: 7
                SpectralHistory {
                    id: plot
                    calm: !page.lively
                    screen: parent.width
                    gap: 14
                    readonly property real half: (height - gap) / 2
                    readonly property var numbers: page.numbered(half, 16)
                    anchors.fill: parent
                    anchors.margins: 24
                    anchors.leftMargin: 76
                    anchors.bottomMargin: 42
                    Connections {
                        target: page.sound
                        // Keep the last eight seconds across picture changes. The
                        // hidden plot stores columns but needs no repaint until shown.
                        enabled: page.visible
                        function onSpectrumFrame(stretch, seconds, left, right, top, now) {
                            plot.append(stretch, seconds, left, right, top, now)
                        }
                    }
                    Repeater {
                        model: 2
                        Item {
                            id: channel
                            required property int index
                            y: index * (plot.half + plot.gap)
                            width: plot.width
                            height: plot.half
                            Small {
                                x: -62
                                anchors.verticalCenter: parent.verticalCenter
                                text: channel.index ? qsTr("R") : qsTr("L")
                                color: channel.index ? "#62DFCE" : "#FF815C"
                            }
                            Repeater {
                                model: page.marks
                                Item {
                                    required property int modelData
                                    width: plot.width
                                    y: channel.height - page.high(modelData, channel.height)
                                    Small {
                                        visible: plot.numbers.includes(parent.modelData)
                                        anchors.right: parent.left
                                        anchors.rightMargin: 14
                                        y: -height / 2
                                        text: page.hzText(parent.modelData)
                                    }
                                    Rectangle { width: parent.width; height: 1; color: page.trace; opacity: parent.modelData === page.heard ? 0.22 : 0.06 }
                                }
                            }
                        }
                    }
                    Repeater {
                        model: 4
                        Item {
                            required property int index
                            x: index * plot.width / 4
                            // (Through both halves, so that a moment is found in the one as in the other.)
                            Rectangle { visible: parent.index > 0; width: 1; height: plot.height; color: page.trace; opacity: 0.07 }
                            Small { y: plot.height + 12; text: qsTr("−%1 s").arg(8 - parent.index * 2) }
                        }
                    }
                    Small { anchors.right: parent.right; y: plot.height + 12; text: qsTr("Now") }
                }
            }

            // Stereo phase. Centre information is upright, differences horizontal.
            Picture {
                id: phase
                saved: 8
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
                        calm: !page.lively
                        anchors.fill: parent
                        sound: phase.visible ? page.sound : null
                    }
                }
            }

            // The harbour, the music in its towers, its signs, its rails and the rain; as Arietta drew it before where
            // there is no graphics card.
            Picture {
                id: harbour
                saved: 22
                readonly property bool possible: GraphicsInfo.api !== GraphicsInfo.Software && quay.item?.works !== false
                Loader {
                    id: quay
                    anchors.fill: parent
                    active: harbour.visible && GraphicsInfo.api !== GraphicsInfo.Software
                    visible: harbour.possible
                    sourceComponent: CityView {
                        id: port
                        place: 1
                        sound: page.sound
                        Component.onCompleted: capture()
                        Connections { target: page.sound; enabled: harbour.possible; function onChanged() { port.capture() } }
                    }
                }
                Experiment { saved: 22; kind: SoundArt.NeonHarbour; visible: opacity > 0 && !harbour.possible }
            }
            Picture {
                id: avenue
                saved: 32
                readonly property bool possible: GraphicsInfo.api !== GraphicsInfo.Software && drive.item?.works !== false
                NoCard { id: noAvenue; visible: !avenue.possible }
                Loader {
                    id: drive
                    anchors.fill: parent
                    active: avenue.visible && GraphicsInfo.api !== GraphicsInfo.Software
                    visible: avenue.possible
                    sourceComponent: CityView {
                        id: city
                        sound: page.sound
                        Component.onCompleted: capture()
                        Connections { target: page.sound; enabled: avenue.possible; function onChanged() { city.capture() } }
                    }
                }
            }

            // Each band a line where its balance puts it: bass low, treble high, left to right, as long as it is wide in stereo.
            // As StereoArt paints it where there is no graphics card.
            Picture {
                id: stage
                saved: 16
                readonly property bool possible: GraphicsInfo.api !== GraphicsInfo.Software && hall.item?.works !== false
                Loader {
                    id: hall
                    anchors.fill: parent
                    active: stage.visible && GraphicsInfo.api !== GraphicsInfo.Software
                    visible: stage.possible
                    sourceComponent: CityView {
                        id: lights
                        place: 3
                        sound: page.sound
                        Component.onCompleted: capture()
                        Connections { target: page.sound; enabled: stage.possible; function onChanged() { lights.capture() } }
                    }
                }
                Stereo { id: painted; saved: 16; kind: StereoArt.Soundstage; visible: opacity > 0 && !stage.possible }
                // (The scale: where the card draws the bands, or the painter.)
                Item {
                    id: scale16
                    readonly property rect plot: stage.possible && hall.item ? hall.item.plot(stage.width, stage.height)
                                                 : Qt.rect(painted.art.x + painted.art.width * 0.08, painted.art.y + painted.art.height * 0.05, painted.art.width * 0.84, painted.art.height * 0.90)
                    readonly property real letters: stage.possible ? Math.max(11, 14 * Math.min(stage.width / 1600, stage.height / 900)) : 12
                    anchors.fill: parent
                    Repeater {
                        model: page.numbered(scale16.plot.height, scale16.letters * 1.4)
                        Small {
                            required property var modelData
                            x: Math.max(2, scale16.plot.x - scale16.letters * 1.6 - width)
                            y: scale16.plot.y + scale16.plot.height - page.high(modelData, scale16.plot.height) - height / 2
                            font.pixelSize: scale16.letters
                            text: page.hzText(modelData)
                        }
                    }
                    Repeater {
                        model: [qsTr("L"), "−50", "0", "+50", qsTr("R")]
                        Small {
                            required property int index
                            required property string modelData
                            x: scale16.plot.x + index * scale16.plot.width / 4 - width / 2
                            y: scale16.plot.y + scale16.plot.height + (stage.height - scale16.plot.y - scale16.plot.height) * 0.56 - height / 2
                            color: index === 0 || index === 4 ? "#A5A2AB" : page.faint
                            font.pixelSize: scale16.letters
                            text: modelData
                        }
                    }
                }
            }
            // A string for each band, low at the left; an attack sets it ringing.
            Stereo {
                id: strings
                saved: 17
                kind: StereoArt.Resonance
                light: LightView.Strings
                Repeater {
                    model: [50, 200, 1000, 5000, 20000]
                    Small {
                        required property var modelData
                        x: Math.min(strings.art.x + page.at(modelData, strings.art.width) - width / 2, strings.width - width - 4)
                        y: strings.art.y + strings.art.height * (strings.lit ? 0.945 : 0.93)
                        text: page.hzText(modelData)
                    }
                }
            }
            // Every note in its place, C at the top, an octave a turn; held chords as shapes.
            Stereo {
                id: stars
                saved: 19
                kind: StereoArt.Constellation
                light: LightView.Stars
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
                        font.pixelSize: Math.max(12, Math.min(26, stars.art.height * 0.034))
                    }
                }
                // The chord, where the notes held are plainly one: its sign as musicians write it, and its
                // notes. Beside the chart, or in the corner where there is no room beside it.
                Column {
                    id: chordName
                    readonly property var picture: stars.drawn
                    readonly property int root: picture ? picture.chordRoot : -1
                    readonly property var letters: [qsTr("C"), qsTr("C♯"), qsTr("D"), qsTr("E♭"), qsTr("E"), qsTr("F"), qsTr("F♯"), qsTr("G"), qsTr("A♭"), qsTr("A"), qsTr("B♭", "the note"), qsTr("B", "the note")]
                    readonly property var kinds: [qsTr("%1 major"), qsTr("%1 minor"), qsTr("%1 seventh"), qsTr("%1 major seventh"), qsTr("%1 minor seventh"), qsTr("%1 diminished")]
                    readonly property var signs: ["", "m", "7", "maj7", "m7", "dim"]
                    readonly property var steps: [[0, 4, 7], [0, 3, 7], [0, 4, 7, 10], [0, 4, 7, 11], [0, 3, 7, 10], [0, 3, 6]]
                    property string shown: ""
                    property string letter: ""
                    property string sign: ""
                    property string notes: ""
                    // A note by its letter (0 C ... 6 B) and its place in the octave.
                    function spelt(which, note) {
                        const plain = [0, 2, 4, 5, 7, 9, 11][which % 7]
                        const off = (note - plain + 18) % 12 - 6
                        if (which % 7 === 6 && off === -1) return letters[10]
                        return letters[plain] + (off > 0 ? "♯".repeat(off) : "♭".repeat(-off))
                    }
                    function name() {
                        if (root < 0) return
                        const kind = picture.chordKind, dark = kind === 1 || kind === 4 || kind === 5
                        // The spelling with the fewer signs: C♯ minor, but D♭ major.
                        const from = [0, dark ? 0 : 1, 1, kind === 5 ? 1 : 2, 2, 3, 3, 4, dark ? 4 : 5, 5, kind === 5 ? 5 : 6, 6][root]
                        letter = spelt(from, root)
                        sign = signs[kind]
                        shown = kinds[kind].arg(letter)
                        notes = steps[kind].map((step, i) => spelt(from + 2 * i, (root + step) % 12)).join(" · ")
                    }
                    onRootChanged: name()
                    Connections { target: chordName.picture; function onChordChanged() { chordName.name() } }
                    readonly property real beside: stars.width - stars.art.x - stars.art.width
                    readonly property bool room: beside > stars.height * 0.30
                    readonly property real size: Math.max(20, stars.height * (room ? 0.125 : 0.06))
                    x: room ? stars.art.x + stars.art.width + Math.min(beside * 0.14, stars.height * 0.08) : 16
                    y: room ? stars.art.y + stars.art.height / 2 - height / 2 : stars.height - height - 12
                    spacing: size * 0.05
                    transformOrigin: Item.Left
                    scale: Math.min(1, (stars.width - x - 12) / Math.max(1, width))          // (a long sign goes in whole)
                    opacity: root >= 0 ? 1 : 0
                    Behavior on opacity { NumberAnimation { duration: 250 } }
                    visible: !page.compact
                    Accessible.role: Accessible.StaticText
                    Accessible.name: shown
                    Row {
                        Text {
                            id: chordRoot
                            textFormat: Text.PlainText
                            text: chordName.letter
                            color: "#F3EFE7"
                            font.family: Theme.face
                            font.pixelSize: chordName.size
                            Accessible.ignored: true
                        }
                        Text {
                            anchors.baseline: chordRoot.baseline
                            textFormat: Text.PlainText
                            text: chordName.sign
                            color: "#D9D4CC"
                            font.family: Theme.face
                            font.weight: Font.Light
                            font.pixelSize: chordName.size * 0.66
                            Accessible.ignored: true
                        }
                    }
                    Small {
                        text: chordName.notes
                        color: "#A5A2AB"
                        readonly property real tall: Math.max(12, chordName.size * 0.24)
                        font.pixelSize: tall
                        font.letterSpacing: tall * 0.12
                    }
                }
            }
            // The stereo spectrum in the grooves of a stationary record.
            Stereo {
                saved: 20
                kind: StereoArt.Vinyl
            }
        }
    }
}
