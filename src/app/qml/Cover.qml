// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick

// An album's picture, or where there is none its first letters on a plain square.
Rectangle {
    id: cover
    property string source
    property string name
    property real taken: 0          // what stands at its foot where there is no picture takes this much of it
    color: Theme.raised

    Text {
        textFormat: Text.PlainText
        anchors.centerIn: parent
        anchors.verticalCenterOffset: -cover.taken / 2
        visible: picture.status !== Image.Ready
        text: {
            const words = cover.name.split(/\s+/).filter(w => w.length > 0)
            return words.slice(0, 2).map(w => w[0]).join("").toUpperCase()
        }
        color: Theme.faint
        font.family: Theme.face
        font.pixelSize: Math.max(12, Math.min(cover.width * 0.3, (cover.height - cover.taken) * 0.5))
        font.weight: Font.Light
    }
    Image {
        id: picture
        anchors.fill: parent
        source: cover.source
        // One of the sizes that are kept (CoverProvider::kept_side), or the picture as it is: asked for by the width
        // itself, every cover in view was read again, and gone meanwhile, while the window's edge was dragged.
        readonly property int side: {
            const pixels = Math.max(cover.width, cover.height) * Screen.devicePixelRatio
            for (const kept of [160, 320, 640, 1280])
                if (pixels <= kept) return kept
            return 2560
        }
        sourceSize: Qt.size(side, side)
        fillMode: Image.PreserveAspectCrop
        asynchronous: true
        cache: true
    }
}
