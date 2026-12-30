// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick

// A VU meter as Arietta drew it before VuMeters.qml, and still does where there is no graphics card: a needle on a scale from
// -20 to +3 VU (0 VU at -6 dBFS, so that a loud master of today swings about the top of the scale).
Item {
    id: m
    property real value: -20
    property string label
    width: 490
    height: 366
    readonly property real cx: width / 2
    readonly property real cy: height - 68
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
    property real peak: -120                 // dBFS, for the lamp
    readonly property real edge: 38          // the case begins here, the card `rim` further in
    readonly property real rim: 13
    readonly property real corner: 8         // of the card, and of all that lies on it
    function round(g, inset, r) { g.beginPath(); g.roundedRect(inset, inset, m.width - 2 * inset, m.height - 2 * inset, r, r) }
    function turned(db) { return (angle(db) - 90) * Math.PI / 180 }
    // A real meter's face: warm card lit from below, black figures, the red end.
    Still {
        magnification: m.magnification
        draw: g => {
            const ink = "#2B211A", red = "#BE2B14", cardAt = m.edge + m.rim
            // The light that falls out of the case, fading to nothing.
            const steps = 60
            for (let k = 0; k < steps; ++k) {
                const out = m.edge * (1 - k / steps)
                g.fillStyle = Qt.rgba(1, 0.63, 0.30, 0.0009 + 0.0085 * Math.pow(k / steps, 2))
                m.round(g, m.edge - out, 14 + out); g.fill()
            }
            // The case: dark metal with a bright upper edge, and the step down to the card.
            const metal = g.createLinearGradient(0, m.edge, 0, m.height - m.edge)
            metal.addColorStop(0, "#47444A"); metal.addColorStop(0.06, "#2C2A2E"); metal.addColorStop(0.9, "#1A191C"); metal.addColorStop(1, "#111013")
            g.fillStyle = metal; m.round(g, m.edge, 14); g.fill()
            g.lineWidth = 1; g.strokeStyle = "#5C585E"; m.round(g, m.edge + 0.5, 13.5); g.stroke()
            g.fillStyle = "#0B0A0C"; m.round(g, cardAt - 2.5, m.corner + 2.5); g.fill()
            g.save()
            m.round(g, cardAt, m.corner); g.clip()
            // The card, brightest over the lamp below it.
            const light = g.createRadialGradient(m.cx, m.height - 20, 20, m.cx, m.height - 70, 330)
            light.addColorStop(0, "#FFF0C9"); light.addColorStop(0.4, "#FADDA3"); light.addColorStop(0.75, "#E3B974"); light.addColorStop(1, "#B98847")
            g.fillStyle = light; g.fillRect(cardAt, cardAt, m.width - 2 * cardAt, m.height - 2 * cardAt)
            // It lies deeper than the case: a shadow along its upper edges.
            for (let k = 0; k < 14; ++k) {
                g.lineWidth = 2 * (k + 1)
                g.strokeStyle = "rgba(60,30,8,0.022)"
                m.round(g, cardAt - 1, m.corner); g.stroke()
            }
            const fall = g.createLinearGradient(0, cardAt, 0, cardAt + 34)
            fall.addColorStop(0, "rgba(50,24,6,0.34)"); fall.addColorStop(1, "rgba(50,24,6,0)")
            g.fillStyle = fall; g.fillRect(cardAt, cardAt, m.width - 2 * cardAt, 34)
            // The scale, and under it the same in per cent of 0 VU.
            const r = m.radius - 46
            g.lineCap = "butt"
            g.lineWidth = 6; g.strokeStyle = red
            g.beginPath(); g.arc(m.cx, m.cy, r + 3, m.turned(0), m.turned(3)); g.stroke()
            g.lineWidth = 1.8; g.strokeStyle = ink
            g.beginPath(); g.arc(m.cx, m.cy, r, m.turned(-20), m.turned(0)); g.stroke()
            function tick(a, from, to, width) {
                g.lineWidth = width
                g.beginPath(); g.moveTo(m.cx + from * Math.cos(a), m.cy + from * Math.sin(a))
                g.lineTo(m.cx + to * Math.cos(a), m.cy + to * Math.sin(a)); g.stroke()
            }
            g.textAlign = "center"; g.textBaseline = "middle"
            g.font = "bold 17px '" + Theme.face + "'"
            for (const db of [-20, -10, -7, -5, -3, -2, -1, 0, 1, 2, 3]) {
                const a = m.turned(db)
                g.strokeStyle = g.fillStyle = db > 0 ? red : ink
                tick(a, r - 0.9, r + 13, 1.9)
                g.fillText(db > 0 ? qsTr("+%1").arg(db) : String(Math.abs(db)), m.cx + (r + 25) * Math.cos(a), m.cy + (r + 25) * Math.sin(a))
            }
            g.strokeStyle = ink
            for (const db of [-15, -8.5, -6, -4, -2.5, -1.5, -0.5]) tick(m.turned(db), r, r + 7, 1.1)
            g.strokeStyle = red
            for (const db of [0.5, 1.5, 2.5]) tick(m.turned(db), r + 5, r + 9, 1.1)
            const lo = Math.pow(10, -20 / 20), hi = Math.pow(10, 3 / 20)
            g.font = "11px '" + Theme.face + "'"
            g.strokeStyle = g.fillStyle = "#7A5B36"
            g.lineWidth = 1
            const zero = (10 / 100 - lo) / (hi - lo)
            g.beginPath(); g.arc(m.cx, m.cy, r - 13, (-m.span + zero * 2 * m.span - 90) * Math.PI / 180, m.turned(0)); g.stroke()
            for (let part = 10; part <= 100; part += 10) {
                const a = (-m.span + (part / 100 - lo) / (hi - lo) * 2 * m.span - 90) * Math.PI / 180
                tick(a, r - 13, r - (part % 20 ? 17 : 20), 1)
                if (part % 20 === 0) g.fillText(part === 100 ? "100%" : String(part), m.cx + (r - 29) * Math.cos(a), m.cy + (r - 29) * Math.sin(a))
            }
            g.fillStyle = ink
            g.font = "bold 34px '" + Theme.face + "'"
            g.fillText("VU", m.cx, m.cy - 112)
            g.font = "bold 17px '" + Theme.face + "'"
            g.fillText(m.label, cardAt + 24, m.height - cardAt - 22)
            g.restore()
        }
    }
    // Draw the moving primitives directly. A hidden source behind a
    // MultiEffect can stay cached until an unrelated item repaints.
    // The needle over its own shadow, which lies farther off towards the tip.
    Repeater {
        model: [{ aside: 6, thick: 4.5, ink: "#38502E0C" }, { aside: 4.5, thick: 2.6, ink: "#40502E0C" }, { aside: 0, thick: 2.2, ink: "#15110F" }]
        Rectangle {
            required property var modelData
            x: m.cx - width / 2 + modelData.aside
            y: m.cy - height + modelData.aside
            width: modelData.thick
            height: m.radius - 38
            radius: width / 2
            antialiasing: true
            color: modelData.ink
            transform: Rotation { origin.x: modelData.thick / 2; origin.y: m.radius - 38; angle: m.angle(m.value) }
        }
    }
    // The cover over its bearing, and the glass over all, no wider than the card.
    Still {
        magnification: m.magnification
        draw: g => {
            const cardAt = m.edge + m.rim, bottom = m.height - cardAt
            g.save()
            m.round(g, cardAt, m.corner); g.clip()
            for (let k = 8; k > 0; --k) {
                g.fillStyle = "rgba(50,26,8,0.05)"
                g.beginPath(); g.arc(m.cx, m.cy + 22, 74 + k, 0, 2 * Math.PI); g.fill()
            }
            const cover = g.createLinearGradient(0, m.cy - 52, 0, bottom)
            cover.addColorStop(0, "#3B383D"); cover.addColorStop(0.25, "#232125"); cover.addColorStop(1, "#131215")
            g.fillStyle = cover
            g.beginPath(); g.arc(m.cx, m.cy + 22, 74, 0, 2 * Math.PI); g.fill()
            g.strokeStyle = "rgba(255,226,180,0.30)"; g.lineWidth = 1.2
            g.beginPath(); g.arc(m.cx, m.cy + 22, 73.2, Math.PI * 1.08, Math.PI * 1.92); g.stroke()
            // The mark's double bar on it.
            g.fillStyle = "#FF5A36"
            g.fillRect(m.cx - 13, m.cy - 22, 26, 4); g.fillRect(m.cx - 13, m.cy - 12, 26, 4)
            // A window's light across the glass.
            const sheen = g.createLinearGradient(cardAt, cardAt, cardAt + 210, cardAt + 190)
            sheen.addColorStop(0, "rgba(255,255,255,0.20)"); sheen.addColorStop(1, "rgba(255,255,255,0.03)")
            g.fillStyle = sheen
            g.beginPath(); g.moveTo(cardAt, cardAt); g.lineTo(m.width * 0.60, cardAt); g.lineTo(m.width * 0.30, bottom); g.lineTo(cardAt, bottom); g.closePath(); g.fill()
            g.restore()
            g.lineWidth = 1; g.strokeStyle = "rgba(255,255,255,0.16)"
            m.round(g, cardAt + 0.5, m.corner - 0.5); g.stroke()
        }
    }
    // The lamp for peaks.
    Rectangle {
        id: lamp
        x: m.width - m.edge - m.rim - 24 - width / 2
        y: m.height - m.edge - m.rim - 22 - height / 2
        width: 13; height: 13; radius: 6.5
        property real lit: 0
        // Blinks where the music jumps up to full scale: the samples' peak there, and the needle well above where it
        // has lately been. By the peak alone it never went out, since a loud master of today is there all the time.
        property real lately: -20
        readonly property real reading: m.value
        property bool over: false
        onReadingChanged: {
            lately += (reading - lately) * 0.012
            over = m.peak > -1 && reading > lately + 3
        }
        onOverChanged: if (over) blink.restart()
        SequentialAnimation {
            id: blink
            NumberAnimation { target: lamp; property: "lit"; to: 1; duration: 40 }
            PauseAnimation { duration: 80 }
            NumberAnimation { target: lamp; property: "lit"; to: 0; duration: 250 }
        }
        color: Qt.tint("#5A2416", Qt.alpha("#FF4A28", lit))
        border.color: "#4A2A16"
        border.width: 1.2
        Rectangle { anchors.centerIn: parent; width: 30; height: 30; radius: 15; z: -1; color: "#FF4A28"; opacity: 0.16 * lamp.lit }
        Rectangle { x: 3; y: 2.4; width: 4; height: 3; radius: 1.5; color: "#FFFFFF"; opacity: 0.35 + 0.3 * lamp.lit }
        Text {
            anchors.right: parent.left
            anchors.rightMargin: 7
            anchors.verticalCenter: parent.verticalCenter
            textFormat: Text.PlainText
            text: qsTr("Peak")
            color: "#2B211A"
            font.family: Theme.face
            font.pixelSize: 13
            Accessible.ignored: true
        }
    }

    // What does not move of a picture, drawn at its displayed resolution, including on a large TV.
    component Still: Canvas {
        required property var draw
        required property real magnification
        width: parent.width * magnification
        height: parent.height * magnification
        transformOrigin: Item.TopLeft
        scale: 1 / magnification
        onPaint: {
            const g = getContext("2d")
            g.reset()
            g.scale(magnification, magnification)
            draw(g)
        }
    }
}
