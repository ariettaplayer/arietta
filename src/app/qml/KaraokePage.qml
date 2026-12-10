// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls.Basic

// The song's words over the whole window, for singing along: the line being sung, large, each
// word lit as it is sung (a word half sung lit by its share), the next line below it; nothing
// else but the way back, the whole screen, and the voice made quieter (voice.h). The words'
// times are the file's own where it has times of single words, else spread over each line by
// their letters (library/lyrics.h). They follow the music between the session's reports by the
// clock, at the speed set (Playback::placeNow).
Item {
    id: page
    readonly property string heading: qsTr("Karaoke")
    // The page alone in the window: no rail, no bar (Main.qml).
    readonly property bool alone: true
    signal backAsked()

    readonly property bool something: playback.playing || playback.waiting
    readonly property var lines: playback.lyrics
    readonly property bool timed: playback.lyricsTimed && lines.length > 0
    readonly property bool whole: ApplicationWindow.window ? ApplicationWindow.window.bare === true : false
    function wholeScreen(on) { if (ApplicationWindow.window) ApplicationWindow.window.fullScreen(on) }

    // Where the music is, thirty times a second while it plays.
    property real now: 0
    Timer {
        interval: 30
        repeat: true
        triggeredOnStart: true
        running: page.visible && page.timed && playback.playing
        onTriggered: page.now = playback.placeNow()
    }
    Connections {
        target: playback
        function onLyricsChanged() { page.now = playback.placeNow() }
        function onLyricLineChanged() { page.now = playback.placeNow() }
    }

    // The first line from `from` on that has something to sing (a line without words is a breath
    // between two verses).
    function withWords(from) {
        for (let i = Math.max(0, from); i < lines.length; ++i)
            if (lines[i].at >= 0 && lines[i].words !== undefined && lines[i].words.length > 0) return i
        return -1
    }
    // The line shown large: the one being sung, or the next one to be.
    readonly property int shown: {
        if (!timed) return -1
        const l = playback.lyricLine
        if (l >= 0 && l < lines.length && lines[l].words !== undefined && lines[l].words.length > 0) return l
        return withWords(l + 1)
    }
    // Lines at the same time as it are its translation; the next line is the first after them.
    readonly property int next: {
        if (shown < 0) return -1
        let i = shown + 1
        while (i < lines.length && lines[i].at === lines[shown].at) ++i
        return withWords(i)
    }
    readonly property string translation: {
        if (shown < 0) return ""
        const own = lines[shown].text
        const parts = own.indexOf("\n") >= 0 ? [own.slice(own.indexOf("\n") + 1)] : []
        for (let i = shown + 1; i < lines.length && lines[i].at === lines[shown].at; ++i)
            if (lines[i].text.length > 0) parts.push(lines[i].text)
        return parts.join("\n")
    }
    readonly property string sungText: shown >= 0 ? lines[shown].text.split("\n")[0] : ""
    // Right-to-left where the line's first letter is of such a script.
    function rightToLeft(text) { return /^[^A-Za-zÀ-ʯͰ-ӿ぀-鿿가-힯]*[֐-ࣿיִ-﷿ﹰ-﻿]/.test(text) }

    readonly property int big: Math.round(Math.max(26, Math.min(width / 16, height / 7)))
    FontMetrics { id: bigMetrics; font.pixelSize: page.big; font.weight: Font.DemiBold }

    // The pieces of the line shown, in rows that fit the page.
    readonly property var rows: {
        if (shown < 0) return []
        const words = lines[shown].words
        const room = width * 0.88
        const out = []
        let row = [], used = 0
        for (let i = 0; i < words.length; ++i) {
            const w = bigMetrics.advanceWidth(words[i].text)
            // (A row ends at a space only: pieces of a word, syllables, stay together where they can.)
            if (row.length > 0 && used + w > room && /\s$/.test(row[row.length - 1].text)) {
                out.push(row)
                row = []
                used = 0
            }
            row.push(words[i])
            used += w
        }
        if (row.length > 0) out.push(row)
        return out
    }

    Rectangle { anchors.fill: parent; color: Theme.night }

    // The way back, the whole screen and the voice, small, in a corner.
    Row {
        id: controls
        anchors.top: parent.top
        anchors.right: parent.right
        anchors.margins: 20
        spacing: 8
        TextButton {
            text: qsTr("Voice quieter")
            name: qsTr("Voice quieter, for singing along")
            lit: playback.voiceQuieter
            onClicked: playback.setVoiceQuieter(!playback.voiceQuieter)
        }
        TextButton {
            text: page.whole ? qsTr("Leave the whole screen") : qsTr("Whole screen")
            onClicked: page.wholeScreen(!page.whole)
        }
        TextButton {
            text: qsTr("Back")
            onClicked: page.backAsked()
        }
    }
    Label2 {
        anchors.top: controls.bottom
        anchors.right: parent.right
        anchors.margins: 20
        width: Math.min(parent.width - 40, 520)
        horizontalAlignment: Text.AlignRight
        visible: text.length > 0
        text: playback.voiceQuieter ? (playback.soundNow.voice || "") : ""
        color: Theme.dim
        wrapMode: Text.Wrap
    }

    Label2 {
        anchors.centerIn: parent
        width: Math.min(parent.width - 80, 760)
        horizontalAlignment: Text.AlignHCenter
        visible: !page.timed
        text: !page.something ? qsTr("Nothing is playing")
              : page.lines.length > 0 ? qsTr("The words of this song have no times, so they cannot be followed here.")
              : qsTr("This song has no words here. “Now playing” can look them up online.")
        font.pixelSize: Theme.large
        font.weight: Font.Light
        wrapMode: Text.Wrap
    }

    Column {
        anchors.centerIn: parent
        anchors.verticalCenterOffset: -page.big * 0.3
        width: parent.width * 0.88
        spacing: page.big * 0.5
        visible: page.timed && page.shown >= 0

        // The line being sung, word by word.
        Column {
            id: sung
            width: parent.width
            spacing: page.big * 0.15
            Accessible.role: Accessible.StaticText
            Accessible.name: page.sungText
            Repeater {
                model: page.rows
                Row {
                    id: row
                    required property var modelData
                    anchors.horizontalCenter: parent.horizontalCenter
                    layoutDirection: page.rightToLeft(page.sungText) ? Qt.RightToLeft : Qt.LeftToRight
                    Repeater {
                        model: row.modelData
                        Item {
                            id: piece
                            required property var modelData
                            readonly property bool rtl: page.rightToLeft(page.sungText)
                            // How much of it is sung: 0 to 1, by its time.
                            readonly property real share: {
                                const from = piece.modelData.from, to = piece.modelData.to
                                if (page.now < from) return 0
                                if (to <= from || page.now >= to) return 1
                                return (page.now - from) / (to - from)
                            }
                            width: bigMetrics.advanceWidth(piece.modelData.text)
                            height: bigMetrics.height
                            Text {
                                textFormat: Text.PlainText
                                Accessible.ignored: true
                                anchors.left: piece.rtl ? undefined : parent.left
                                anchors.right: piece.rtl ? parent.right : undefined
                                text: piece.modelData.text
                                color: Theme.paper
                                font: bigMetrics.font
                            }
                            Item {
                                anchors.left: piece.rtl ? undefined : parent.left
                                anchors.right: piece.rtl ? parent.right : undefined
                                width: parent.width * piece.share
                                height: parent.height
                                clip: true
                                Text {
                                    textFormat: Text.PlainText
                                    Accessible.ignored: true
                                    anchors.left: piece.rtl ? undefined : parent.left
                                    anchors.right: piece.rtl ? parent.right : undefined
                                    text: piece.modelData.text
                                    color: Theme.signal
                                    font: bigMetrics.font
                                }
                            }
                        }
                    }
                }
            }
        }
        // Its translation, where the file has one.
        Text {
            textFormat: Text.PlainText
            width: parent.width
            visible: text.length > 0
            horizontalAlignment: Text.AlignHCenter
            text: page.translation
            color: Theme.dim
            font.pixelSize: Math.round(page.big * 0.42)
            wrapMode: Text.Wrap
        }
        // The next line, smaller.
        Text {
            textFormat: Text.PlainText
            width: parent.width
            topPadding: page.big * 0.3
            horizontalAlignment: Text.AlignHCenter
            text: page.next >= 0 ? page.lines[page.next].text.split("\n")[0] : ""
            color: Theme.dim
            font.pixelSize: Math.round(page.big * 0.55)
            wrapMode: Text.Wrap
        }
    }

    // F11: the whole screen and back (Escape leaves it too, and then the page; leaving the page
    // leaves the whole screen: Main.qml).
    Shortcut { sequence: "F11"; enabled: page.visible; onActivated: page.wholeScreen(!page.whole) }
}
