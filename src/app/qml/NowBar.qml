// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Layouts

// What plays, along the bottom: the track and what happens to its samples on their way to the device,
// the keys, and the place in it.
Rectangle {
    id: bar
    signal playedAsked()               // where what plays is from: its album, the CD in the drive, or "Now playing"
    signal queueAsked()
    signal nowAsked()
    signal miniAsked()
    signal outputSettingsAsked()
    signal outputAsked(string kind, string id)
    property bool focusedPlayer: false
    signal exitFocus()
    height: 106
    color: Theme.night
    // The pointer rests on the mark or on the line beside it.
    // What is shown is from the CD in the drive, which has a page of its own.
    readonly property bool discHere: playback.discId.length > 0 && playback.discId === discs.discId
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
    // The whole way, and why the bars of the mark are lit or why not: said over the bar when the pointer rests
    // on them or on the short line beside them.
    Rectangle {
        visible: bar.whyShown && playback.exactWhy.length > 0
        anchors.bottom: parent.top
        anchors.bottomMargin: 8
        x: 12
        width: Math.min(560, bar.width - 24)
        height: whyText.implicitHeight + 24
        color: Theme.raised
        border.color: playback.bitPerfect ? Theme.signal : Theme.line
        Text {
            id: whyText
            textFormat: Text.PlainText
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.top: parent.top
            anchors.margins: 12
            text: playback.pathWords + "\n\n" + playback.exactWhy
            color: Theme.paper
            font.pixelSize: Theme.small
            wrapMode: Text.Wrap
        }
    }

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
                enabled: playback.playing || playback.waiting
                name: playback.albumId > 0 ? qsTr("Open the album") : bar.discHere ? qsTr("Open the CD") : qsTr("Now playing")
                description: playback.albumTitle
                onActivated: bar.playedAsked()
            }
        }
        ColumnLayout {
            id: song
            readonly property real room: Math.max(190, Math.min(bar.width * 0.24, 480))
            Layout.preferredWidth: room
            Layout.maximumWidth: room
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
                    Layout.maximumWidth: song.room * (playback.albumTitle ? 0.55 : 1)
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
                        enabled: playback.albumId > 0 || playback.discId.length > 0
                        name: playback.albumId > 0 ? qsTr("Open the album %1").arg(playback.albumTitle) : bar.discHere ? qsTr("Open the CD %1").arg(playback.albumTitle) : qsTr("Now playing: %1").arg(playback.albumTitle)
                        onActivated: bar.playedAsked()
                    }
                }
            }
            Label2 {
                Layout.fillWidth: true
                visible: playback.playing
                text: playback.sourceWords
                color: Theme.faint
            }
            // The way to the device. The two bars of the mark are lit when what reaches the device
            // is what is in the file, sample for sample.
            RowLayout {
                id: pathRow
                Layout.fillWidth: true
                Layout.topMargin: 2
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
                }
                // The way in a word or two and the device: the whole line has no room here, and cut off in the middle it
                // said nothing. It is said when the pointer rests here, and the page "now playing" has it step by step.
                Item {
                    id: pathLine
                    objectName: "pathLine"
                    Layout.fillWidth: true
                    implicitHeight: Math.max(pathWords.implicitHeight, pathName.implicitHeight)
                    readonly property color ink: pathArea.containsMouse ? Theme.signal : playback.bitPerfect ? Theme.paper : Theme.dim
                    Label2 {
                        id: pathWords
                        Accessible.ignored: true
                        text: playback.pathShort + (pathName.text.length > 0 ? "  ·  " : "")
                        color: pathLine.ink
                    }
                    // (A name, as long as its maker likes: it alone is cut where there is no room.)
                    Text {
                        id: pathName
                        textFormat: Text.PlainText
                        Accessible.ignored: true
                        anchors.left: pathWords.right
                        anchors.right: parent.right
                        anchors.baseline: pathWords.baseline
                        text: playback.pathDevice
                        color: pathLine.ink
                        font.pixelSize: Theme.small
                        elide: Text.ElideRight
                    }
                    Press {
                        id: pathArea
                        anchors.margins: -4
                        name: playback.bitPerfect ? qsTr("Signal path, bit-perfect") : qsTr("Signal path")
                        description: playback.pathWords + (playback.exactWhy.length > 0 ? ". " + playback.exactWhy : "")
                        onActivated: bar.nowAsked()
                    }
                }
            }
        }

        // The keys, and the place in the track: in the middle of the window where it is wide.
        ColumnLayout {
            Layout.fillWidth: true
            Layout.rightMargin: Math.max(0, Math.min(1, (bar.width - 1400) / 400)) * Math.max(0, song.width + 72 + 12 + 16 - volumes.width - 20)
            spacing: 6
            RowLayout {
                Layout.alignment: Qt.AlignHCenter
                spacing: 8
                // A key: flat, a sign on it. The one that plays and pauses is wider, with the red line under it.
                component Key: Rectangle {
                    id: key
                    property string shape
                    property bool main: false
                    property bool lit: false               // a switch that is on
                    property alias press: keyArea
                    signal activated()
                    implicitWidth: main ? 60 : 44
                    implicitHeight: 32
                    color: keyArea.containsMouse ? Qt.tint(Theme.raised, Theme.light ? "#14000000" : "#14FFFFFF") : Theme.raised
                    Sign {
                        anchors.centerIn: parent
                        implicitWidth: key.main ? 24 : 19
                        implicitHeight: implicitWidth
                        shape: key.shape
                        color: key.lit ? Theme.signal : key.press.checkable && !keyArea.containsMouse ? Theme.dim : Theme.paper
                    }
                    Rectangle {
                        visible: key.main
                        anchors.bottom: parent.bottom
                        width: parent.width
                        height: 3
                        color: Theme.signal
                    }
                    Press { id: keyArea; ring: -3; onActivated: key.activated() }
                }
                // Off, single tracks, whole albums: what is shuffled is said by the sign (the albums'
                // square among the ways) and by its words.
                Key {
                    shape: playback.shuffleMode === 2 ? "shuffleAlbums" : "shuffle"
                    lit: playback.shuffle
                    press.checkable: true
                    press.checked: playback.shuffle
                    press.name: playback.shuffleMode === 2 ? qsTr("shuffle albums") : playback.shuffleMode === 1 ? qsTr("shuffle tracks") : qsTr("shuffle")
                    press.tip: playback.shuffleMode === 2 ? qsTr("Shuffles albums, each kept whole") : playback.shuffleMode === 1 ? qsTr("Shuffles tracks") : qsTr("Shuffle")
                    onActivated: playback.cycleShuffle()
                }
                Repeater {
                    model: ["previous", "pause", "next"]
                    Key {
                        required property string modelData
                        main: modelData === "pause"
                        shape: main ? (playback.playing && !playback.paused ? "pause" : "play") : modelData
                        press.name: main ? (playback.playing && !playback.paused ? qsTr("Pause") : qsTr("Play"))
                                    : modelData === "next" ? qsTr("Next track") : qsTr("Previous track")
                        onActivated: main ? playback.togglePause() : modelData === "next" ? playback.next() : playback.previous()
                    }
                }
                // What is repeated is said: all that is in the queue, or the track being heard (a 1 in the sign).
                Key {
                    shape: playback.repeat === 2 ? "repeatTrack" : "repeat"
                    lit: playback.repeat > 0
                    press.checkable: true
                    press.checked: playback.repeat > 0
                    press.name: playback.repeat === 2 ? qsTr("repeat track") : playback.repeat === 1 ? qsTr("repeat queue") : qsTr("repeat")
                    press.tip: playback.repeat === 2 ? qsTr("Repeats this track") : playback.repeat === 1 ? qsTr("Repeats the queue") : qsTr("Repeat")
                    onActivated: playback.cycleRepeat()
                }
                // Stop when this track has ended (for one stop).
                Key {
                    shape: "stopAfter"
                    visible: playback.playing
                    lit: playback.stopAfter
                    press.checkable: true
                    press.checked: playback.stopAfter
                    press.name: qsTr("Stop after this track")
                    press.tip: playback.stopAfter ? qsTr("Stops after this track") : qsTr("Stop after this track")
                    onActivated: playback.toggleStopAfter()
                }
                // Another speed or pitch, lit while it is on; a click goes back to as recorded and
                // again to what was set. Not there until a speed or pitch has been set.
                Label2 {
                    Accessible.ignored: true
                    Layout.leftMargin: 6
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
                    live: !playback.live && playback.duration > 0
                    handle: true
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
        }

        // The volume and the queue.
        ColumnLayout {
            id: volumes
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
                        objectName: "outputList"
                        onOpened: goOn(true)
                        onActionsChanged: goOnSoon()
                        // It grows upwards from the button, and the players on the network answer after a while: they
                        // come on top, the newest first, so that nothing already shown moves.
                        actions: {
                            const here = [], away = []
                            // Named as in Settings, with the way there behind it (one device may have several).
                            const way = { pipewire: "PipeWire", alsa: "ALSA", asio: "ASIO", wasapi: "WASAPI", "wasapi-exclusive": "WASAPI exclusive",
                                          cast: "Google Cast", airplay: "AirPlay", network: "UPnP", endpoint: "Arietta endpoint" }
                            for (let i = 0; i < playback.outputs.count; ++i) {
                                const kind = playback.outputs.value(i, "kind")
                                const id = playback.outputs.value(i, "outputId")
                                const item = { key: kind + "|" + id, text: playback.outputs.value(i, "name") + (kind === "default" ? "" : "  ·  " + (way[kind] ?? kind)) + (playback.outputs.value(i, "away") ? "  ·  " + qsTr("no answer") : ""), checked: playback.outputs.value(i, "chosen"),
                                               act: () => bar.outputAsked(kind, id) }
                                if (["cast", "airplay", "network", "endpoint"].includes(kind)) away.unshift(item)
                                else here.push(item)
                            }
                            const looking = playback.listingOutputs ? [{ text: qsTr("Looking for outputs…"), enabled: false }] : []
                            return [...looking, ...away, ...here, { text: qsTr("Output settings…"), act: () => bar.outputSettingsAsked() }]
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
