// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Layouts

// What plays, along the bottom: the track, the keys, the place in it, and what happens to the
// samples on their way to the device.
Rectangle {
    id: bar
    signal albumAsked(var albumId)
    signal queueAsked()
    signal nowAsked()
    signal miniAsked()
    height: 96
    color: Theme.panel
    // The pointer rests on the mark or on the line beside it.
    property bool pointed: markArea.containsMouse || pathArea.containsMouse
    property bool whyShown: false
    property bool queueGrew: false
    property int queueWas: playback.queue.count
    Connections {
        target: playback.queue
        function onCountChanged() {
            if (playback.queue.count > bar.queueWas) {
                bar.queueGrew = true
                grewTimer.restart()
            }
            bar.queueWas = playback.queue.count
        }
    }
    Timer { id: grewTimer; interval: 2500; onTriggered: bar.queueGrew = false }
    onPointedChanged: if (!pointed) whyShown = false
    Timer { interval: 450; running: bar.pointed; onTriggered: bar.whyShown = true }

    Rectangle { width: parent.width; height: 1; color: Theme.line }

    RowLayout {
        anchors.fill: parent
        anchors.leftMargin: 12
        anchors.rightMargin: 20
        spacing: 16

        // The track.
        Cover {
            Layout.preferredWidth: 72
            Layout.preferredHeight: 72
            source: playback.cover
            name: playback.albumTitle.length > 0 ? playback.albumTitle : playback.title
            opacity: playback.playing ? 1 : playback.waiting ? 0.6 : 0.35
            Press {
                enabled: playback.albumId > 0
                name: qsTr("Open the album")
                description: playback.albumTitle
                onActivated: bar.albumAsked(playback.albumId)
            }
        }
        ColumnLayout {
            Layout.preferredWidth: 250
            Layout.maximumWidth: 250
            spacing: 3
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
                    onActivated: bar.nowAsked()
                }
            }
            Text {
                textFormat: Text.PlainText
                Layout.fillWidth: true
                visible: playback.playing || playback.waiting
                text: playback.artist + (playback.albumTitle.length > 0 ? "  ·  " + playback.albumTitle : "")
                color: Theme.dim
                font.pixelSize: Theme.small
                elide: Text.ElideRight
            }
            Label2 {
                Layout.fillWidth: true
                visible: playback.playing
                text: playback.sourceText
                color: Theme.faint
            }
        }

        // The keys, the place in the track, and the way to the device under them.
        ColumnLayout {
            Layout.fillWidth: true
            spacing: 4
            RowLayout {
                Layout.alignment: Qt.AlignHCenter
                spacing: 26
                // Stop when this track has ended (for one stop).
                Label2 {
                    Accessible.ignored: true
                    text: qsTr("stop after this")
                    caps: true
                    visible: playback.playing
                    color: playback.stopAfter ? Theme.signal : Theme.dim
                    Press { anchors.margins: -8; ring: 4; checkable: true; checked: playback.stopAfter; onActivated: playback.toggleStopAfter() }
                }
                // Off, single tracks, whole albums.
                Label2 {
                    Accessible.ignored: true
                    // What is shuffled is said: the queue's tracks, or its albums, each kept whole.
                    text: playback.shuffleMode === 2 ? qsTr("shuffle albums") : playback.shuffleMode === 1 ? qsTr("shuffle tracks") : qsTr("shuffle")
                    caps: true
                    color: playback.shuffle ? Theme.signal : Theme.dim
                    Press { anchors.margins: -8; ring: 4; checkable: true; checked: playback.shuffle; onActivated: playback.cycleShuffle() }
                }
                Repeater {
                    model: [{ sign: "⏮", act: "previous" }, { sign: "", act: "pause" }, { sign: "⏭", act: "next" }]
                    Text {
                        textFormat: Text.PlainText
                        Accessible.ignored: true
                        required property var modelData
                        text: modelData.act === "pause" ? (playback.playing && !playback.paused ? "⏸" : "▶") : modelData.sign
                        color: key.containsMouse ? Theme.signal : Theme.paper
                        font.family: Theme.face
                        font.pixelSize: modelData.act === "pause" ? 30 : 20
                        Layout.preferredWidth: 34
                        horizontalAlignment: Text.AlignHCenter
                        Press {
                            id: key
                            anchors.margins: -6
                            ring: 2
                            name: modelData.act === "pause" ? (playback.playing && !playback.paused ? qsTr("Pause") : qsTr("Play"))
                                  : modelData.act === "next" ? qsTr("Next track") : qsTr("Previous track")
                            onActivated: modelData.act === "pause" ? playback.togglePause() : modelData.act === "next" ? playback.next() : playback.previous()
                        }
                    }
                }
                Label2 {
                    Accessible.ignored: true
                    // What is repeated is said: all that is in the queue, or the track being heard.
                    // ("repeat", lit, said nothing of which; it was taken for the track.)
                    text: playback.repeat === 2 ? qsTr("repeat track") : playback.repeat === 1 ? qsTr("repeat queue") : qsTr("repeat")
                    caps: true
                    color: playback.repeat > 0 ? Theme.signal : Theme.dim
                    Press { anchors.margins: -8; ring: 4; checkable: true; checked: playback.repeat > 0; onActivated: playback.cycleRepeat() }
                }
                // Another speed or pitch, lit while it is on; a click goes back to as recorded and
                // again to what was set. Not there until a speed or pitch has been set.
                Label2 {
                    Accessible.ignored: true
                    visible: playback.speedShort.length > 0
                    text: playback.speedShort
                    caps: true
                    color: playback.speedOn ? Theme.signal : Theme.dim
                    Press { anchors.margins: -8; ring: 4; checkable: true; checked: playback.speedOn; onActivated: playback.toggleSpeed() }
                }
            }
            RowLayout {
                Layout.fillWidth: true
                spacing: 10
                Label2 {
                    text: library.timeText(seek.shown)
                    Layout.preferredWidth: 44
                    horizontalAlignment: Text.AlignRight
                    color: Theme.paper
                }
                SeekBar {
                    id: seek
                    Layout.fillWidth: true
                    to: Math.max(playback.duration, 0.001)
                    value: playback.position
                    live: playback.playing && playback.duration > 0
                    name: qsTr("Place in the track")
                    valueText: qsTr("%1 of %2").arg(library.timeText(seek.shown)).arg(library.timeText(playback.duration))
                    stepSize: 5
                    onMoved: value => playback.seek(value)
                }
                Label2 {
                    // A station goes on for as long as one listens.
                    text: playback.live ? qsTr("live") : library.timeText(playback.duration)
                    caps: playback.live
                    Layout.preferredWidth: 44
                }
            }
            // Nothing plays, but there is a place to go on from.
            Label2 {
                Layout.alignment: Qt.AlignHCenter
                visible: playback.waiting
                text: qsTr("play goes on from here")
                caps: true
                color: Theme.faint
            }
            // The way to the device. The two bars of the mark are lit when what reaches the device
            // is what is in the file, sample for sample.
            RowLayout {
                id: pathRow
                Layout.fillWidth: true
                Layout.leftMargin: 54
                Layout.rightMargin: 54
                spacing: 8
                visible: playback.playing
                Item {
                    id: mark
                    implicitWidth: 12
                    implicitHeight: 9
                    Layout.alignment: Qt.AlignVCenter
                    Column {
                        spacing: 3
                        Repeater {
                            model: 2
                            Rectangle { width: 12; height: 3; color: playback.bitPerfect ? Theme.signal : Theme.faint }
                        }
                    }
                    // keys: the path line beside it, which says the same and why
                    MouseArea { id: markArea; anchors.fill: parent; anchors.margins: -10; hoverEnabled: true; cursorShape: Qt.PointingHandCursor; onClicked: bar.nowAsked() }
                    // Why the bars are lit, or why not: said when the pointer rests on them or on the line.
                    Rectangle {
                        visible: bar.whyShown && playback.exactWhy.length > 0
                        anchors.bottom: parent.top
                        anchors.bottomMargin: 14
                        anchors.left: parent.left
                        width: Math.min(560, pathRow.width)
                        height: whyText.implicitHeight + 20
                        color: Theme.raised
                        border.color: playback.bitPerfect ? Theme.signal : Theme.line
                        Text {
                            textFormat: Text.PlainText
                            id: whyText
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
                // The whole way in one line; the page "now playing" has it step by step.
                Label2 {
                    Accessible.ignored: true
                    Layout.fillWidth: true
                    text: playback.pathText
                    color: pathArea.containsMouse ? Theme.signal : playback.bitPerfect ? Theme.paper : Theme.dim
                    elide: Text.ElideRight
                    Press {
                        id: pathArea
                        anchors.margins: -4
                        name: playback.bitPerfect ? qsTr("Signal path, bit-perfect") : qsTr("Signal path")
                        description: playback.pathText + (playback.exactWhy.length > 0 ? ". " + playback.exactWhy : "")
                        onActivated: bar.nowAsked()
                    }
                }
            }
        }

        // The volume and the queue.
        ColumnLayout {
            Layout.preferredWidth: 170
            Layout.maximumWidth: 170
            spacing: 6
            RowLayout {
                spacing: 8
                Label2 { text: qsTr("volume"); caps: true; Accessible.ignored: true }
                Item { Layout.fillWidth: true }
                Label2 {
                    Accessible.ignored: true
                    text: playback.volumeDb <= -100 ? qsTr("silent") : playback.volumeDb < 0 ? qsTr("%1 dB").arg(Math.round(volume.shown)) : qsTr("full")
                    color: playback.volumeDb < 0 ? Theme.signal : Theme.paper
                }
            }
            SeekBar {
                id: volume
                Layout.fillWidth: true
                from: -60
                to: 0
                value: Math.max(-60, playback.volumeDb)
                name: qsTr("Volume")
                valueText: playback.volumeDb <= -100 ? qsTr("silent") : playback.volumeDb < 0 ? qsTr("%1 dB").arg(Math.round(volume.shown)) : qsTr("full")
                stepSize: 3
                onMoved: value => playback.setVolumeDb(Math.round(value))
            }
            RowLayout {
                spacing: 8
                Label2 {
                    Accessible.ignored: true
                    text: playback.queue.count === 0 ? qsTr("queue")
                          : playback.currentIndex >= 0 ? qsTr("queue · %1 of %2").arg(playback.currentIndex + 1).arg(playback.queue.count)
                          : qsTr("queue · %1").arg(playback.queue.count)
                    caps: true
                    // Lit for a moment when something was added to it: the queue is not in view, this is.
                    color: queueArea.containsMouse || bar.queueGrew ? Theme.signal : Theme.dim
                    Press { id: queueArea; anchors.margins: -6; ring: 3; onActivated: bar.queueAsked() }
                }
                Item { Layout.fillWidth: true }
                // The mini player in this window's place (MiniPlayer.qml; also Ctrl+M).
                Label2 {
                    Accessible.ignored: true
                    text: qsTr("mini")
                    caps: true
                    color: miniArea.containsMouse ? Theme.signal : Theme.dim
                    Press {
                        id: miniArea
                        anchors.margins: -6
                        ring: 3
                        name: qsTr("Mini player")
                        description: qsTr("A small window with what plays, in place of this one (Ctrl+M)")
                        onActivated: bar.miniAsked()
                    }
                }
            }
        }
    }
}
