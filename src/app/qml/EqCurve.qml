// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick

// What the equaliser's profile in use does, from 20 Hz to 20 kHz, louder upwards (in the signal's
// colour), and faintly behind it the curves of `others` (the other kept profiles for the same
// headphones), so that a click on another profile shows at once how it differs.
Item {
    id: box
    property var others: []
    readonly property int count: 240
    property var mine: []
    property var theirs: []
    property real span: 12
    readonly property int margin: 30
    readonly property int foot: 18
    implicitHeight: 200

    Accessible.role: Accessible.Graphic
    Accessible.name: qsTr("The curve of \"%1\"").arg(playback.eqName)

    function xOf(hz) { return margin + (width - margin) * Math.log(Math.max(20, Math.min(20000, hz)) / 20) / Math.log(1000) }
    function yOf(db) {
        const h = height - foot
        return h / 2 - Math.max(-span, Math.min(span, db)) / span * h / 2
    }
    // Read anew when the profile in use, its filters or the others change; drawn from these.
    function gather() {
        mine = playback.eqCurveOf(playback.eqName, count)
        const all = []
        for (const name of others) {
            const curve = playback.eqCurveOf(name, count)
            if (curve.length > 0) all.push(curve)
        }
        theirs = all
        let most = 6
        for (const curve of [mine].concat(all))
            for (let i = 0; i < curve.length; ++i) most = Math.max(most, Math.abs(curve[i]))
        span = most <= 11 ? 12 : most <= 17 ? 18 : 24
        canvas.requestPaint()
    }
    Component.onCompleted: gather()
    onOthersChanged: gather()
    Connections {
        target: playback
        function onEqChanged() { box.gather() }
        function onEqEdited() { box.gather() }
    }

    Canvas {
        id: canvas
        anchors.fill: parent
        onPaint: {
            const ctx = getContext("2d")
            ctx.reset()
            ctx.lineWidth = 1
            const h = height - box.foot
            for (const hz of [20, 50, 100, 200, 500, 1000, 2000, 5000, 10000, 20000]) {
                const x = Math.round(box.xOf(hz)) + 0.5
                ctx.strokeStyle = Theme.line
                ctx.beginPath()
                ctx.moveTo(x, 0)
                ctx.lineTo(x, h)
                ctx.stroke()
            }
            for (let db = -box.span; db <= box.span; db += 6) {
                const y = Math.round(box.yOf(db)) + 0.5
                ctx.strokeStyle = db === 0 ? Theme.faint : Theme.line
                ctx.beginPath()
                ctx.moveTo(box.margin, y)
                ctx.lineTo(width, y)
                ctx.stroke()
            }
            const draw = curve => {
                ctx.beginPath()
                for (let i = 0; i < curve.length; ++i) {
                    const x = box.margin + i / (curve.length - 1) * (width - box.margin), y = box.yOf(curve[i])
                    if (i === 0) ctx.moveTo(x, y)
                    else ctx.lineTo(x, y)
                }
                ctx.stroke()
            }
            ctx.strokeStyle = Theme.faint
            ctx.lineWidth = 1
            for (const curve of box.theirs) draw(curve)
            ctx.strokeStyle = Theme.signal
            ctx.lineWidth = 2
            draw(box.mine)
        }
        onWidthChanged: requestPaint()
        onHeightChanged: requestPaint()
    }
    // The scales: hertz below, decibels on the left.
    Repeater {
        model: [{ hz: 20, word: "20" }, { hz: 100, word: "100" }, { hz: 1000, word: "1k" }, { hz: 10000, word: "10k" }, { hz: 20000, word: "20k" }]
        Label2 {
            required property var modelData
            x: Math.min(box.width - width, Math.max(box.margin, box.xOf(modelData.hz) - width / 2))
            y: box.height - box.foot + 3
            text: modelData.word
            font.pixelSize: Theme.small
            color: Theme.faint
        }
    }
    Repeater {
        model: [box.span, box.span / 2, 0, -box.span / 2, -box.span]
        Label2 {
            required property real modelData
            x: 0
            y: Math.max(0, Math.min(box.height - box.foot - height, box.yOf(modelData) - height / 2))
            text: modelData > 0 ? "+" + modelData : modelData.toString()
            font.pixelSize: Theme.small
            color: Theme.faint
        }
    }
}
