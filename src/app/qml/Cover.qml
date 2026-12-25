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
        sourceSize.width: Math.max(64, Math.round(cover.width * 2))
        sourceSize.height: Math.max(64, Math.round(cover.height * 2))
        fillMode: Image.PreserveAspectCrop
        asynchronous: true
        cache: true
    }
}
