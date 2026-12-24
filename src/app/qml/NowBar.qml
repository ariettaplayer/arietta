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
    signal outputSettingsAsked()
    property bool focusedPlayer: false
    signal exitFocus()
    height: 106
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

        TextButton {
            visible: bar.focusedPlayer
            text: qsTr("Back")
            name: qsTr("Show navigation (Esc)")
            onClicked: bar.exitFocus()
        }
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
            Layout.preferredWidth: bar.width < 1050 ? 160 : 250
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
            RowLayout {
                Layout.fillWidth: true
                visible: playback.playing || playback.waiting
                spacing: 5
                ArtistLink {
                    visible: text.length > 0
                    text: playback.artist
                    track: playback.trackId
                    Layout.maximumWidth: playback.albumTitle ? (bar.width < 1050 ? 80 : 140) : (bar.width < 1050 ? 160 : 250)
                    font.pixelSize: Theme.small + 1
                }
                Label2 { visible: playback.artist.length > 0 && playback.albumTitle.length > 0; text: "·" }
                Text {
                    Layout.fillWidth: true
                    textFormat: Text.PlainText
                    text: playback.albumTitle
                    color: albumLink.containsMouse ? Theme.signal : Theme.dim
                    font.pixelSize: Theme.small + 1
                    elide: Text.ElideRight
                    Press {
                        id: albumLink
                        enabled: playback.albumId > 0
                        name: qsTr("Open the album %1").arg(playback.albumTitle)
                        onActivated: bar.albumAsked(playback.albumId)
                    }
                }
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
                spacing: bar.width < 1050 ? 17 : 26
                // Stop when this track has ended (for one stop).
                Sign {
                    shape: "stopAfter"
                    visible: playback.playing
                    color: playback.stopAfter ? Theme.signal : stopArea.containsMouse ? Theme.paper : Theme.dim
                    Press {
                        id: stopArea
                        anchors.margins: -8
                        ring: 4
                        checkable: true
                        checked: playback.stopAfter
                        name: qsTr("Stop after this track")
                        tip: playback.stopAfter ? qsTr("Stops after this track") : qsTr("Stop after this track")
                        onActivated: playback.toggleStopAfter()
                    }
                }
                // Off, single tracks, whole albums: what is shuffled is said by the sign (the albums'
                // square among the ways) and by its words.
                Sign {
                    shape: playback.shuffleMode === 2 ? "shuffleAlbums" : "shuffle"
                    color: playback.shuffle ? Theme.signal : shuffleArea.containsMouse ? Theme.paper : Theme.dim
                    Press {
                        id: shuffleArea
                        anchors.margins: -8
                        ring: 4
                        checkable: true
                        checked: playback.shuffle
                        name: playback.shuffleMode === 2 ? qsTr("shuffle albums") : playback.shuffleMode === 1 ? qsTr("shuffle tracks") : qsTr("shuffle")
                        tip: playback.shuffleMode === 2 ? qsTr("Shuffles albums, each kept whole") : playback.shuffleMode === 1 ? qsTr("Shuffles tracks") : qsTr("Shuffle")
                        onActivated: playback.cycleShuffle()
                    }
                }
                Repeater {
                    model: ["previous", "pause", "next"]
                    Sign {
                        required property string modelData
                        shape: modelData === "pause" ? (playback.playing && !playback.paused ? "pause" : "play") : modelData
                        color: key.containsMouse ? Theme.signal : modelData === "pause" ? Theme.signal : Theme.paper
                        scale: key.containsMouse ? 1.1 : 1
                        Behavior on scale { NumberAnimation { duration: 100 } }
                        implicitWidth: modelData === "pause" ? 36 : 24
                        implicitHeight: modelData === "pause" ? 36 : 24
                        Layout.preferredWidth: 34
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
                // What is repeated is said: all that is in the queue, or the track being heard (a 1 in the sign).
                Sign {
                    shape: playback.repeat === 2 ? "repeatTrack" : "repeat"
                    color: playback.repeat > 0 ? Theme.signal : repeatArea.containsMouse ? Theme.paper : Theme.dim
                    Press {
                        id: repeatArea
                        anchors.margins: -8
                        ring: 4
                        checkable: true
                        checked: playback.repeat > 0
                        name: playback.repeat === 2 ? qsTr("repeat track") : playback.repeat === 1 ? qsTr("repeat queue") : qsTr("repeat")
                        tip: playback.repeat === 2 ? qsTr("Repeats this track") : playback.repeat === 1 ? qsTr("Repeats the queue") : qsTr("Repeat")
                        onActivated: playback.cycleRepeat()
                    }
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
                Layout.leftMargin: 44
                Layout.rightMargin: 44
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
                // A click silences, and brings the level back (Ctrl+Shift+Down).
                Sign {
                    shape: playback.volumeDb <= -100 ? "muted" : "volume"
                    implicitWidth: 18
                    implicitHeight: 18
                    color: muteArea.containsMouse ? Theme.signal : playback.volumeDb < 0 ? Theme.signal : Theme.dim
                    Press {
                        id: muteArea
                        anchors.margins: -6
                        ring: 3
                        name: playback.volumeDb <= -100 ? qsTr("Sound again") : qsTr("Silence")
                        tip: playback.volumeDb <= -100 ? qsTr("Sound again (Ctrl+Shift+Down)") : qsTr("Silence (Ctrl+Shift+Down)")
                        onActivated: playback.toggleMute()
                    }
                }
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
                // The queue: its sign and where in it the music is.
                Item {
                    implicitWidth: queueRow.implicitWidth
                    implicitHeight: queueRow.implicitHeight
                    Row {
                        id: queueRow
                        scale: bar.queueGrew ? 1.08 : 1
                        Behavior on scale { NumberAnimation { duration: 150 } }
                        spacing: 8
                        Sign {
                            shape: "queue"
                            implicitWidth: 18
                            implicitHeight: 18
                            anchors.verticalCenter: parent.verticalCenter
                            // Lit for a moment when something was added to it: the queue is not in view, this is.
                            color: queueArea.containsMouse || bar.queueGrew ? Theme.signal : Theme.dim
                        }
                        Label2 {
                            Accessible.ignored: true
                            anchors.verticalCenter: parent.verticalCenter
                            text: playback.queue.count === 0 ? "" : playback.currentIndex >= 0 ? qsTr("%1 of %2").arg(playback.currentIndex + 1).arg(playback.queue.count) : qsTr("%n track(s)", "", playback.queue.count)
                            color: queueArea.containsMouse || bar.queueGrew ? Theme.signal : Theme.dim
                        }
                    }
                    Press {
                        id: queueArea
                        anchors.margins: -6
                        ring: 3
                        name: playback.queue.count === 0 ? qsTr("queue")
                              : playback.currentIndex >= 0 ? qsTr("queue · %1 of %2").arg(playback.currentIndex + 1).arg(playback.queue.count)
                              : qsTr("queue · %1").arg(playback.queue.count)
                        tip: qsTr("The queue")
                        onActivated: bar.queueAsked()
                    }
                }
                Item { Layout.fillWidth: true }
                Sign {
                    shape: "output"
                    implicitWidth: 20
                    implicitHeight: 20
                    color: outputArea.containsMouse || outputs.opened ? Theme.signal : Theme.dim
                    Press {
                        id: outputArea
                        anchors.margins: -4
                        name: qsTr("Choose output")
                        tip: name
                        onActivated: {
                            if (outputs.visible) {
                                outputs.close()
                                return
                            }
                            playback.listOutputs()
                            outputs.open()
                        }
                    }
                    RowMenu {
                        id: outputs
                        ofButton: true
                        y: -height - 10
                        x: parent.width - width
                        width: 440
                        onOpened: ready()
                        onActionsChanged: if (opened) Qt.callLater(ready)
                        actions: {
                            const items = []
                            if (playback.listingOutputs) items.push({ text: qsTr("Looking for outputs…"), enabled: false })
                            for (let i = 0; i < playback.outputs.count; ++i) {
                                const kind = playback.outputs.value(i, "kind")
                                const id = playback.outputs.value(i, "outputId")
                                // Named as in Settings, with the way there behind it (one device may have several).
                                const way = { pipewire: "PipeWire", alsa: "ALSA", asio: "ASIO", wasapi: "WASAPI", "wasapi-exclusive": "WASAPI exclusive",
                                              cast: "Google Cast", airplay: "AirPlay", network: "UPnP", endpoint: "Arietta endpoint" }
                                items.push({ text: playback.outputs.value(i, "name") + (kind === "default" ? "" : "  ·  " + (way[kind] ?? kind)), checked: playback.outputs.value(i, "chosen"),
                                             act: () => playback.chooseOutput(kind, id) })
                            }
                            items.push({ text: qsTr("Output settings…"), act: () => bar.outputSettingsAsked() })
                            return items
                        }
                    }
                }
                // The mini player in this window's place (MiniPlayer.qml; also Ctrl+M).
                Sign {
                    shape: "mini"
                    implicitWidth: 18
                    implicitHeight: 18
                    color: miniArea.containsMouse ? Theme.signal : Theme.dim
                    Press {
                        id: miniArea
                        anchors.margins: -6
                        ring: 3
                        name: qsTr("Mini player")
                        description: qsTr("A small window with what plays, in place of this one (Ctrl+M)")
                        tip: qsTr("Mini player (Ctrl+M)")
                        onActivated: bar.miniAsked()
                    }
                }
            }
        }
    }
}
