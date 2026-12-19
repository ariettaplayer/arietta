// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick

// A sign drawn, where every player has one (shuffle, repeat, the queue, the volume): in place of a
// word, which does not fit a narrow window or a longer language. Drawn on a canvas from paths on
// a grid of 24, filled and stroked, so that it is the same picture with the software renderer and
// takes the theme's colours. What it means is said by whoever holds it (a Press's name, a tip).
Canvas {
    id: sign
    property string shape                // a name of kShapes
    property color color: Theme.paper
    implicitWidth: 22
    implicitHeight: 22
    Accessible.ignored: true

    // fill: closed paths to fill; stroke: lines of 2 on the grid of 24.
    readonly property var shapes: ({
        output: { stroke: "M3 16 V4 H21 V16 H17 M7 16 H3", fill: "M5 21 L12 12 L19 21 Z" },
        play: { fill: "M7 4 L20 12 L7 20 Z" },
        pause: { fill: "M6 4 H10.5 V20 H6 Z M13.5 4 H18 V20 H13.5 Z" },
        previous: { fill: "M5 5 H7.5 V19 H5 Z M20 5 L9 12 L20 19 Z" },
        next: { fill: "M16.5 5 H19 V19 H16.5 Z M4 5 L15 12 L4 19 Z" },
        shuffle: { stroke: "M2 7 H7 L15 17 H19 M2 17 H7 L9.6 13.8 M12.4 10.2 L15 7 H19", fill: "M18 3.5 L22.5 7 L18 10.5 Z M18 13.5 L22.5 17 L18 20.5 Z" },
        // shuffled by albums: the albums' squares between the crossing ways
        shuffleAlbums: { stroke: "M2 7 H7 L15 17 H19 M2 17 H7 L9.6 13.8 M12.4 10.2 L15 7 H19", fill: "M18 3.5 L22.5 7 L18 10.5 Z M18 13.5 L22.5 17 L18 20.5 Z M9.5 1 H14.5 V6 H9.5 Z" },
        repeat: { stroke: "M4 12 V8 H17 M20 12 V16 H7", fill: "M16 4.5 L20.5 8 L16 11.5 Z M8 12.5 L3.5 16 L8 19.5 Z" },
        repeatTrack: { stroke: "M4 12 V8 H17 M20 12 V16 H7 M11 10.5 L12.5 9.6 V14", fill: "M16 4.5 L20.5 8 L16 11.5 Z M8 12.5 L3.5 16 L8 19.5 Z" },
        stopAfter: { fill: "M3 6 L10 12 L3 18 Z M13 7 H20 V17 H13 Z" },
        queue: { stroke: "M3 6 H16 M3 11 H16 M3 16 H10", fill: "M13.5 13.5 L20.5 17.25 L13.5 21 Z" },
        mini: { stroke: "M3 5 H21 V19 H3 Z", fill: "M12 12 H20 V18 H12 Z" },
        volume: { fill: "M3 9 H7 L12.5 4.5 V19.5 L7 15 H3 Z", stroke: "M15.5 9 Q17.5 12 15.5 15 M18 6.5 Q21.5 12 18 17.5" },
        clear: { stroke: "M6 6 L18 18 M18 6 L6 18" },
        muted: { fill: "M3 9 H7 L12.5 4.5 V19.5 L7 15 H3 Z", stroke: "M15.5 9 L21 15 M21 9 L15.5 15" }
    })
    onShapeChanged: requestPaint()
    onColorChanged: requestPaint()
    onWidthChanged: requestPaint()
    onHeightChanged: requestPaint()
    onPaint: {
        const ctx = getContext("2d")
        ctx.reset()
        const s = shapes[shape]
        if (!s) return
        ctx.scale(width / 24, height / 24)
        if (s.fill) {
            ctx.fillStyle = color
            ctx.path = s.fill
            ctx.fill()
        }
        if (s.stroke) {
            ctx.strokeStyle = color
            ctx.lineWidth = 2
            ctx.lineJoin = "miter"
            ctx.lineCap = "butt"
            ctx.beginPath()
            ctx.path = s.stroke
            ctx.stroke()
        }
    }
}
