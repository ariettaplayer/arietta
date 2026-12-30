// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Layouts

// The mini player: a small window in the full window's place (never beside it), with what plays,
// its keys, the place in it and the mark. desktop.h shows the one and hides the other; closing
// this one brings the full window back. Its size and place are kept apart from the full
// window's (main.cpp), and it may be kept above other windows where the system lets a program
// ask for that (Settings, General).
Window {
    id: mini
    objectName: "miniPlayer"
    // A window of its own: one that belonged to the full window would go with it (it is hidden
    // meanwhile) and have no place of its own in the task bar.
    transientParent: null
    visible: false
    width: 440
    height: 150
    minimumWidth: 360
    minimumHeight: 130
    title: playback.playing ? playback.title + qsTr(" · Arietta") : "Arietta"
    color: Theme.night

    // The full window, on a page of it ("now", or "played": where what plays is from) or as it was left ("").
    signal fullAsked(string page)
    signal quitAsked()
    onClosing: close => {
        close.accepted = false
        mini.fullAsked("")
    }

    // The player's keys, as in the full window; Ctrl+M goes back to it. Escape takes the keys off
    // what they are on, so that the space bar plays and pauses again.
    PlayerKeys {
        onMiniAsked: mini.fullAsked("")
        onQuitAsked: mini.quitAsked()
    }
    Item { id: keysAway; objectName: "keysAway" }
    Shortcut { sequence: "Escape"; onActivated: keysAway.forceActiveFocus() }

    // Why the mark's bars are lit, or why not: said when the pointer rests on it or the keys are on it.
    property bool whyShown: false
    readonly property bool pointed: markPress.containsMouse || markPress.activeFocus
    onPointedChanged: if (!pointed) whyShown = false
    Timer { interval: 450; running: mini.pointed && !mini.whyShown; onTriggered: mini.whyShown = true }

    RowLayout {
        anchors.fill: parent
        anchors.margins: 12
        spacing: 14

        Cover {
            readonly property real side: Math.min(mini.height - 24, mini.width * 0.3)
            Layout.preferredWidth: side
            Layout.preferredHeight: side
            Layout.alignment: Qt.AlignVCenter
            source: playback.cover
            name: playback.albumTitle.length > 0 ? playback.albumTitle : playback.title
            opacity: playback.playing ? 1 : playback.waiting ? 0.6 : 0.35
            Press {
                enabled: playback.playing || playback.waiting
                name: playback.albumId > 0 ? qsTr("Open the album") : playback.discId.length > 0 && playback.discId === discs.discId ? qsTr("Open the CD") : qsTr("Now playing")
                description: playback.albumTitle
                onActivated: mini.fullAsked("played")
            }
        }

        ColumnLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            spacing: 4
            RowLayout {
                Layout.fillWidth: true
                spacing: 8
                Text {
                    textFormat: Text.PlainText
                    Layout.fillWidth: true
                    text: playback.playing || playback.waiting ? playback.title : qsTr("Nothing is playing")
                    color: titleArea.containsMouse ? Theme.signal : playback.playing ? Theme.paper : Theme.dim
                    font.pixelSize: Theme.normal + 1
                    elide: Text.ElideRight
                    Press {
                        id: titleArea
                        enabled: playback.playing || playback.waiting
                        name: qsTr("Now playing: %1").arg(parent.text)
                        description: playback.artist
                        onActivated: mini.fullAsked("now")
                    }
                }
                // Back to the full window as it was left (also Ctrl+M, or closing this one).
                Label2 {
                    Accessible.ignored: true
                    Layout.alignment: Qt.AlignTop
                    text: qsTr("full window")
                    caps: true
                    color: fullArea.containsMouse ? Theme.signal : Theme.dim
                    Press {
                        id: fullArea
                        anchors.margins: -6
                        ring: 3
                        name: qsTr("The full window")
                        description: qsTr("Arietta's full window in place of this one (Ctrl+M)")
                        onActivated: mini.fullAsked("")
                    }
                }
            }
            Text {
                textFormat: Text.PlainText
                Layout.fillWidth: true
                visible: playback.playing || playback.waiting
                text: playback.artist
                color: Theme.dim
                font.pixelSize: Theme.small
                elide: Text.ElideRight
            }
            Item { Layout.fillHeight: true }

            // The place in the track, as in the bar of the full window.
            RowLayout {
                Layout.fillWidth: true
                spacing: 8
                Label2 {
                    text: library.timeText(seek.shown)
                    Layout.preferredWidth: 40
                    horizontalAlignment: Text.AlignRight
                    color: Theme.paper
                }
                SeekBar {
                    id: seek
                    Layout.fillWidth: true
                    to: Math.max(playback.duration, 0.001)
                    value: playback.position
                    live: !playback.live && playback.duration > 0
                    name: qsTr("Place in the track")
                    valueText: qsTr("%1 of %2").arg(library.timeText(seek.shown)).arg(library.timeText(playback.duration))
                    stepSize: 5
                    onMoved: value => playback.seek(value)
                }
                Label2 {
                    // A station goes on for as long as one listens.
                    text: playback.live ? qsTr("live") : library.timeText(playback.duration)
                    caps: playback.live
                    Layout.preferredWidth: 40
                }
            }

            // The keys, and the mark: its two bars lit when what reaches the device is what is in
            // the file, sample for sample.
            RowLayout {
                Layout.fillWidth: true
                spacing: 18
                Repeater {
                    model: ["previous", "pause", "next"]
                    Sign {
                        required property string modelData
                        shape: modelData === "pause" ? (playback.playing && !playback.paused ? "pause" : "play") : modelData
                        color: key.containsMouse ? Theme.signal : Theme.paper
                        implicitWidth: modelData === "pause" ? 28 : 19
                        implicitHeight: modelData === "pause" ? 28 : 19
                        Layout.preferredWidth: 32
                        Layout.alignment: Qt.AlignVCenter
                        Press {
                            id: key
                            anchors.margins: -6
                            ring: 2
                            name: modelData === "pause" ? (playback.playing && !playback.paused ? qsTr("Pause") : qsTr("Play"))
                                  : modelData === "next" ? qsTr("Next track") : qsTr("Previous track")
                            onActivated: modelData === "pause" ? playback.togglePause() : modelData === "next" ? playback.next() : playback.previous()
                        }
                    }
                }
                Item { Layout.fillWidth: true }
                Item {
                    id: mark
                    visible: playback.playing
                    implicitWidth: 12
                    implicitHeight: 9
                    Layout.alignment: Qt.AlignVCenter
                    Layout.rightMargin: 6
                    Column {
                        spacing: 3
                        Repeater {
                            model: 2
                            Rectangle { width: 12; height: 3; color: playback.bitPerfect ? Theme.signal : Theme.faint }
                        }
                    }
                    // The way to the device, step by step, is on "now playing" of the full window.
                    Press {
                        id: markPress
                        anchors.margins: -10
                        ring: 6
                        name: playback.bitPerfect ? qsTr("Signal path, bit-perfect") : qsTr("Signal path")
                        description: playback.pathWords + (playback.exactWhy.length > 0 ? ". " + playback.exactWhy : "")
                        onActivated: mini.fullAsked("now")
                    }
                }
            }
        }
    }

    // What the mark means for what plays, over the upper part of the window (there is no room
    // beside it), the keys' row left free.
    Rectangle {
        visible: mini.whyShown && playback.exactWhy.length > 0
        z: 10
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        anchors.margins: 8
        height: Math.min(whyText.implicitHeight + 20, mini.height - 52)
        clip: true
        color: Theme.raised
        border.color: playback.bitPerfect ? Theme.signal : Theme.line
        Text {
            id: whyText
            textFormat: Text.PlainText
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.top: parent.top
            anchors.margins: 10
            text: playback.exactWhy
            color: Theme.paper
            font.pixelSize: Theme.small
            wrapMode: Text.Wrap
        }
    }
}
