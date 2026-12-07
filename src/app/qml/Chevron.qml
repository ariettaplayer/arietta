// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick

// A small triangle: a list opens here (down), or which way an order runs (up: lowest first).
Canvas {
    id: sign
    property bool up: false
    property color color: Theme.dim
    implicitWidth: 9
    implicitHeight: 5
    onUpChanged: requestPaint()
    onColorChanged: requestPaint()
    onPaint: {
        const c = getContext("2d")
        c.reset()
        c.fillStyle = sign.color
        c.beginPath()
        if (sign.up) {
            c.moveTo(0, height)
            c.lineTo(width, height)
            c.lineTo(width / 2, 0)
        } else {
            c.moveTo(0, 0)
            c.lineTo(width, 0)
            c.lineTo(width / 2, height)
        }
        c.closePath()
        c.fill()
    }
}
