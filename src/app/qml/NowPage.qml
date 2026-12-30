// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts

// What plays, large: the cover, the track and what comes next, and beside them the way of its samples
// from the file to the device step by step; or, where the song has words, its words, with the line
// being sung lit where somebody wrote the times down.
Item {
    id: page
    readonly property string heading: qsTr("Now playing")
    readonly property bool something: playback.playing || playback.waiting
    // What is shown is from the CD in the drive, which has a page of its own.
    readonly property bool discHere: playback.discId.length > 0 && playback.discId === discs.discId
    // The words are shown if the listener chose them and the song has some.
    property bool wordsChosen: playback.setting("lyricsShown", false) === true
    readonly property bool hasWords: playback.lyrics.length > 0
    // A song without words in its files may have them looked up online (not a station).
    readonly property bool canLookUp: something && !playback.live
    readonly property bool showWords: wordsChosen && (hasWords || canLookUp)
    function chooseWords(on) {
        wordsChosen = on
        playback.setSetting("lyricsShown", on)
    }

    Label2 {
        anchors.centerIn: parent
        visible: !page.something
        text: qsTr("Nothing is playing")
        font.pixelSize: Theme.large
        font.weight: Font.Light
    }

    // The cover and the track on the left, what comes next under them; on the right, in a panel of its
    // own, the way of the samples to the device or the song's words: as wide for the one as for the other, so
    // that nothing moves when one goes from this to that.
    readonly property real beside: Math.round(Math.max(270, Math.min(width * 0.38, 640)))
    readonly property int edge: height < 480 ? 16 : 28

    Item {
        id: stage
        anchors.fill: parent
        anchors.margins: page.edge
        anchors.rightMargin: page.beside + page.edge
        visible: page.something

        // The cover, as large as there is room beside the track's names.
        Cover {
            id: cover
            readonly property real side: Math.floor(Math.max(120, Math.min(titles.height, stage.width * (stage.width < 480 ? 0.52 : 0.58), 960)))
            width: side
            height: side
            anchors.verticalCenter: titles.verticalCenter
            source: playback.cover
            name: playback.albumTitle.length > 0 ? playback.albumTitle : playback.title
            // (Tab goes to the album's name beside it, which does the same.)
            Press {
                keyed: false
                enabled: playback.albumId > 0 || page.discHere
                name: page.discHere ? qsTr("Open the CD") : qsTr("Open the album")
                onActivated: ApplicationWindow.window.openPlayed()
            }
        }

        // The track, in the middle beside its cover. (It scrolls where a long note has no room.)
        Flickable {
            id: titles
            anchors.left: cover.right
            anchors.leftMargin: Math.max(16, Math.min(40, stage.width * 0.04))
            anchors.right: parent.right
            anchors.top: parent.top
            anchors.bottom: next.top
            anchors.bottomMargin: next.visible ? (page.height < 480 ? 12 : 24) : 0
            contentHeight: Math.max(height, names.implicitHeight)
            clip: contentHeight > height
            boundsBehavior: Flickable.StopAtBounds
            ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }
            ColumnLayout {
                id: names
                width: titles.width - 8
                y: Math.max(0, (titles.height - implicitHeight) / 2)
                spacing: 6

                Text {
                    textFormat: Text.PlainText
                    Layout.fillWidth: true
                    text: playback.title
                    color: Theme.paper
                    // As large as the page is, and smaller the more there is of it.
                    readonly property real most: Math.max(22, Math.min(page.width * 0.034, page.height * 0.075, 68))
                    font.pixelSize: Math.round(Math.max(20, most * (text.length > 60 ? 0.55 : text.length > 32 ? 0.68 : text.length > 16 ? 0.82 : 1)))
                    font.weight: Font.Bold
                    lineHeight: 1.05
                    wrapMode: Text.Wrap
                    maximumLineCount: 4
                    elide: Text.ElideRight
                }
                ArtistLink {
                    Layout.fillWidth: true
                    Layout.topMargin: 4
                    visible: text.length > 0
                    text: playback.artist
                    track: playback.trackId
                    ink: Theme.paper
                    font.pixelSize: page.height < 480 ? Theme.normal + 1 : page.width > 1500 ? Theme.normal + 8 : Theme.normal + 4
                    wrapMode: Text.Wrap
                    maximumLineCount: page.height < 480 ? 1 : 2
                    elide: Text.ElideRight
                }
                Text {
                    textFormat: Text.PlainText
                    Layout.fillWidth: true
                    visible: playback.albumTitle.length > 0
                    text: playback.albumTitle
                    color: albumArea.containsMouse ? Theme.signal : Theme.dim
                    font.pixelSize: page.height < 480 ? Theme.normal : page.width > 1500 ? Theme.normal + 4 : Theme.normal + 1
                    wrapMode: Text.Wrap
                    maximumLineCount: page.height < 480 ? 1 : 2
                    elide: Text.ElideRight
                    Press {
                        id: albumArea
                        enabled: playback.albumId > 0 || page.discHere
                        name: (page.discHere ? qsTr("Open the CD %1") : qsTr("Open the album %1")).arg(playback.albumTitle)
                        onActivated: ApplicationWindow.window.openPlayed()
                    }
                }

                // How much it is liked (for tracks of the library).
                Rating {
                    id: liked
                    Layout.topMargin: 10
                    visible: playback.trackId > 0
                    side: 12
                    spacing: 6
                    says: true
                    value: 0
                    onRated: value => library.rate(playback.trackId, value)
                    function look() { value = playback.trackId > 0 ? library.ratingOf(playback.trackId) : 0 }
                    Component.onCompleted: look()
                    Connections {
                        target: playback
                        function onTrackChanged() { liked.look() }
                    }
                    Connections {
                        target: library
                        function onRatingChanged(track) { if (track === playback.trackId) liked.look() }
                    }
                }

                // The listener's own notes on the track and its album, and a way to write one.
                Item {
                    id: notes
                    Layout.fillWidth: true
                    Layout.topMargin: 8
                    implicitHeight: noteColumn.implicitHeight
                    visible: playback.trackId > 0
                    property string track: ""
                    property string album: ""
                    function look() {
                        track = playback.trackId > 0 ? library.trackNote(playback.trackId) : ""
                        album = playback.albumId > 0 ? library.albumNote(playback.albumId) : ""
                    }
                    Component.onCompleted: look()
                    Connections {
                        target: playback
                        function onTrackChanged() { notes.look() }
                    }
                    Connections {
                        target: library
                        function onNotesChanged() { notes.look() }
                    }
                    Column {
                        id: noteColumn
                        width: parent.width
                        spacing: 4
                        Text {
                            objectName: "trackNote"
                            textFormat: Text.PlainText
                            width: parent.width
                            visible: notes.track.length > 0
                            text: notes.track
                            color: Theme.paper
                            font.pixelSize: Theme.normal
                            font.italic: true
                            wrapMode: Text.Wrap
                            maximumLineCount: 4
                            elide: Text.ElideRight
                        }
                        Text {
                            objectName: "albumNoteNow"
                            textFormat: Text.PlainText
                            width: parent.width
                            visible: notes.album.length > 0
                            text: qsTr("On the album: %1").arg(notes.album)
                            color: Theme.dim
                            font.pixelSize: Theme.normal
                            font.italic: true
                            wrapMode: Text.Wrap
                            maximumLineCount: 3
                            elide: Text.ElideRight
                        }
                        Label2 {
                            text: notes.track.length > 0 ? qsTr("Change the note") : qsTr("Write a note")
                            color: noteLink.containsMouse || noteLink.activeFocus ? Theme.signal : Theme.dim
                            font.underline: noteLink.containsMouse
                            Press {
                                id: noteLink
                                anchors.margins: -4
                                ring: 3
                                name: notes.track.length > 0 ? qsTr("Change your note on this track") : qsTr("Write a note on this track")
                                onActivated: ApplicationWindow.window.editNote("track", playback.trackId, playback.title)
                            }
                        }
                    }
                }
            }
        }

        // What comes next: as many cards as fit.
        Column {
            id: next
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.bottom: parent.bottom
            visible: nextList.count > 0
            height: visible ? implicitHeight : 0
            spacing: 10
            Label2 {
                width: parent.width
                text: playback.stopAfter ? qsTr("Next (after a stop: this track is the last for now)") : qsTr("Next")
                wrapMode: Text.Wrap
                elide: Text.ElideNone
                caps: true
                color: Theme.signal
            }
            Row {
                id: cards
                spacing: 10
                readonly property int most: Math.max(1, Math.min(5, Math.floor((next.width + spacing) / (page.width > 1500 ? 230 : 160))))
                readonly property real wide: Math.min(page.width > 1500 ? 380 : 260, Math.floor((next.width + spacing) / Math.min(most, Math.max(1, nextList.count)) - spacing))
                Repeater {
                    id: nextList
                    model: page.coming()
                    Rectangle {
                        id: card
                        required property var modelData
                        required property int index
                        visible: index < cards.most
                        width: cards.wide
                        height: 56
                        color: nextArea.containsMouse ? Theme.raised : Theme.panel
                        Column {
                            anchors.left: parent.left
                            anchors.right: parent.right
                            anchors.margins: 12
                            anchors.verticalCenter: parent.verticalCenter
                            spacing: 3
                            Text {
                                textFormat: Text.PlainText
                                Accessible.ignored: true
                                width: parent.width
                                text: card.modelData.title
                                color: Theme.paper
                                font.pixelSize: Theme.normal
                                elide: Text.ElideRight
                            }
                            Text {
                                textFormat: Text.PlainText
                                Accessible.ignored: true
                                width: parent.width
                                visible: text.length > 0
                                text: card.modelData.artist
                                color: Theme.dim
                                font.pixelSize: Theme.small
                                elide: Text.ElideRight
                            }
                        }
                        Press {
                            id: nextArea
                            name: qsTr("Play %1").arg(card.modelData.title + (card.modelData.artist.length > 0 ? ", " + card.modelData.artist : ""))
                            onActivated: playback.playEntry(card.modelData.entry)
                        }
                    }
                }
            }
        }
    }

    Rectangle {
        anchors.right: parent.right
        anchors.top: parent.top
        anchors.bottom: parent.bottom
        objectName: "besideTrack"
        width: page.beside
        visible: page.something
        color: Theme.deep
        Rectangle { width: 1; height: parent.height; color: Theme.line }

        ColumnLayout {
            anchors.fill: parent
            anchors.margins: page.edge
            anchors.leftMargin: page.edge + 1
            anchors.rightMargin: page.edge - 8
            spacing: 0

            // What the panel shows: the way to the device, or the song's words where it has some.
            RowLayout {
                Layout.fillWidth: true
                Layout.bottomMargin: page.height < 480 ? 12 : 22
                spacing: 22
                Label2 {
                    text: qsTr("Signal path")
                    caps: true
                    color: !page.showWords ? Theme.signal : wayArea.containsMouse ? Theme.paper : Theme.dim
                    Accessible.ignored: true
                    Press {
                        id: wayArea
                        anchors.margins: -6
                        ring: 4
                        role: Accessible.PageTab
                        checkable: true
                        checked: !page.showWords
                        onActivated: page.chooseWords(false)
                    }
                }
                Label2 {
                    visible: page.hasWords || page.canLookUp
                    text: qsTr("Lyrics")
                    caps: true
                    color: page.showWords ? Theme.signal : wordsArea.containsMouse ? Theme.paper : Theme.dim
                    Accessible.ignored: true
                    Press {
                        id: wordsArea
                        anchors.margins: -6
                        ring: 4
                        role: Accessible.PageTab
                        checkable: true
                        checked: page.showWords
                        onActivated: page.chooseWords(true)
                    }
                }
                Item { Layout.fillWidth: true }
            }

            // The way to the device: the file, each thing Arietta does to its samples, and what becomes of
            // them from there. The line through it is lit where nothing changes them.
            Flickable {
                id: flick
                Layout.fillWidth: true
                Layout.fillHeight: true
                visible: !page.showWords
                contentHeight: column.implicitHeight
                clip: true
                boundsBehavior: Flickable.StopAtBounds
                ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }
                ColumnLayout {
                    id: column
                    width: flick.width - 12
                    spacing: 0
                    // How far the steps stand apart: as far as the panel has room for, a long way closer.
                    readonly property int air: Math.round(Math.max(12, Math.min(way.count > 5 ? 18 : way.count > 3 ? 30 : 72, page.height * (way.count > 3 ? 0.045 : 0.09))))
                    readonly property bool wide: page.width > 1500

                    Label2 {
                        visible: !playback.playing
                        Layout.fillWidth: true
                        wrapMode: Text.Wrap
                        text: qsTr("Shown while it plays: the output is only opened then.")
                    }
                    Repeater {
                        id: way
                        model: playback.playing ? page.steps() : []
                        RowLayout {
                            id: step
                            required property var modelData
                            required property int index
                            Layout.fillWidth: true
                            spacing: page.height < 480 ? 12 : 18
                            // The line, with a mark at each step: the file's and the device's squares, a bar for what
                            // is done between them.
                            Item {
                                Layout.preferredWidth: 14
                                Layout.fillHeight: true
                                Rectangle {
                                    x: 6
                                    width: playback.bitPerfect ? 3 : 2
                                    y: step.index === 0 ? 8 : 0
                                    height: step.modelData.last ? 8 : parent.height - y
                                    color: playback.bitPerfect ? Theme.signal : Theme.faint
                                    opacity: playback.bitPerfect ? 1 : 0.55
                                }
                                Rectangle {
                                    readonly property bool stage: step.modelData.kind === "stage"
                                    x: 0
                                    y: 8 - height / 2
                                    width: 14
                                    height: stage ? 4 : 14
                                    color: step.modelData.kind === "device" ? (playback.bitPerfect ? Theme.signal : Theme.faint) : stage ? Theme.dim : Theme.paper
                                }
                            }
                            ColumnLayout {
                                Layout.fillWidth: true
                                Layout.bottomMargin: step.modelData.last ? 0 : column.air
                                spacing: 5
                                Label2 { text: step.modelData.label; caps: true; color: Theme.dim }
                                Text {
                                    textFormat: Text.PlainText
                                    Layout.fillWidth: true
                                    text: step.modelData.text.replace(/(\d) (MHz|kHz|Hz|dB|ch|Kan|kan|bits|Bit|bita)(?![a-z])/g, "$1\u00a0$2")      // (a number stays with its unit)
                                    color: stepArea.containsMouse ? Theme.signal : step.modelData.kind === "device" && !playback.bitPerfect ? Theme.dim : Theme.paper
                                    font.family: Theme.face
                                    font.pixelSize: column.wide ? Theme.normal + 5 : page.height < 480 ? Theme.normal : Theme.normal + 2
                                    wrapMode: Text.Wrap
                                    // A step leads to the setting behind it (the equaliser, Settings' Sound or
                                    // Output, the album of the file).
                                    Press {
                                        id: stepArea
                                        readonly property string lead: page.leadOf(step.modelData.stage)
                                        enabled: lead.length > 0
                                        visible: enabled
                                        anchors.margins: -3
                                        name: step.modelData.text
                                        description: page.leadWords(lead)
                                        tip: description
                                        onActivated: page.follow(step.modelData.stage)
                                    }
                                }
                            }
                        }
                    }

                    // In a sentence: whether the device gets exactly what is in the file, and if not, why.
                    Text {
                        textFormat: Text.PlainText
                        Layout.fillWidth: true
                        Layout.topMargin: 20
                        Layout.leftMargin: page.height < 480 ? 26 : 32
                        visible: playback.playing && text.length > 0
                        text: playback.exactWhy
                        color: playback.bitPerfect ? Theme.paper : Theme.dim
                        font.pixelSize: Theme.small + 1
                        lineHeight: 1.25
                        wrapMode: Text.Wrap
                    }
                    // Where the way is the one reason, and the same device taken directly gets the file as it is.
                    ColumnLayout {
                        id: straight
                        Layout.fillWidth: true
                        Layout.topMargin: 10
                        Layout.leftMargin: page.height < 480 ? 26 : 32
                        spacing: 6
                        visible: playback.straight.name !== undefined
                        TextButton {
                            objectName: "straight"
                            Layout.maximumWidth: straight.width
                            text: qsTr("Play straight to it")
                            description: note.text
                            shownWith: straight                // (that it will be louder is seen before it is pressed)
                            onClicked: playback.goStraight()
                        }
                        Label2 {
                            id: note
                            Layout.fillWidth: true
                            text: playback.straight.louder ? qsTr("%1 then gets exactly what is in the file, and other programs cannot use it meanwhile. It will be louder, since your system turns it down now: playback pauses first.").arg(playback.straight.name ?? "")
                                                           : qsTr("%1 then gets exactly what is in the file. Other programs cannot use it meanwhile.").arg(playback.straight.name ?? "")
                            wrapMode: Text.Wrap
                        }
                    }
                }
            }

            // The words. With times, the line being sung is lit and kept in the middle, and a
            // click on a line goes to where it is sung; the list is left alone for a while
            // after the listener moved it by hand.
            // No words in the song's files: they may be looked up, when the listener asks. (It scrolls where the
            // window is small: what is said to whom could not be read to its end.)
            Flickable {
                id: noWords
                Layout.fillWidth: true
                Layout.fillHeight: true
                Layout.topMargin: 8
                visible: page.showWords && !page.hasWords
                contentHeight: offer.implicitHeight
                clip: contentHeight > height
                boundsBehavior: Flickable.StopAtBounds
                ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

                ColumnLayout {
                    id: offer
                    width: noWords.width - 12
                    spacing: 14
                    Label2 {
                        Layout.fillWidth: true
                        text: qsTr("This song's files have no words.")
                        font.pixelSize: Theme.normal + 1
                        color: Theme.paper
                        wrapMode: Text.Wrap
                    }
                    TextButton {
                        text: lyricsLookup.busy ? qsTr("Looking…") : qsTr("Look them up online")
                        enabledNow: !lyricsLookup.busy
                        onClicked: if (!lyricsLookup.busy) lyricsLookup.lookUp()
                    }
                    Label2 {
                        Layout.fillWidth: true
                        text: qsTr("This asks LRCLIB, a free collection of song words on the internet, with the song's title, artist, album and length, and nothing else. What is found is kept by Arietta, not written into the files.")
                        color: Theme.dim
                        wrapMode: Text.Wrap
                    }
                    Label2 {
                        Layout.fillWidth: true
                        visible: text.length > 0
                        text: lyricsLookup.said
                        color: lyricsLookup.failed ? Theme.signal : Theme.dim
                        wrapMode: Text.Wrap
                    }
                }
            }

            ListView {
                id: words
                Layout.fillWidth: true
                Layout.fillHeight: true
                Layout.topMargin: 4
                visible: page.showWords && page.hasWords
                clip: true
                boundsBehavior: Flickable.StopAtBounds
                model: page.showWords ? playback.lyrics : []
                ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }
                // The second the line being sung is sung at: two lines at one time (the words and their translation) are lit together.
                readonly property real sungAt: playback.lyricsTimed && playback.lyricLine >= 0 && playback.lyricLine < count ? playback.lyrics[playback.lyricLine].at : -1
                property bool held: false
                objectName: "words"
                // With the keys on them they are moved by the arrows, a page at a time and to either end.
                activeFocusOnTab: visible
                Accessible.role: Accessible.List
                Accessible.name: qsTr("Lyrics")
                Accessible.focusable: true
                Ring { shown: words.activeFocus }
                Keys.onPressed: event => {
                    if ((event.modifiers & ~Qt.KeypadModifier) !== Qt.NoModifier) return
                    const least = originY, most = originY + Math.max(0, contentHeight - height)
                    const to = { [Qt.Key_Up]: contentY - 60, [Qt.Key_Down]: contentY + 60, [Qt.Key_PageUp]: contentY - height * 0.9,
                                 [Qt.Key_PageDown]: contentY + height * 0.9, [Qt.Key_Home]: least, [Qt.Key_End]: most }[event.key]
                    if (to === undefined) return
                    event.accepted = true
                    held = true
                    letGo.restart()
                    contentY = Math.max(least, Math.min(most, to))
                }
                // The keys on one of the buttons under the last line: left where they are seen.
                function footHasKeys() {
                    for (let i = Window.activeFocusItem; i; i = i.parent) if (i === footerItem) return true
                    return false
                }
                header: Item { width: 1; height: 4 }
                footer: Column {
                    width: words.width - 12
                    topPadding: 24
                    bottomPadding: 4
                    spacing: 10
                    Label2 {
                        width: parent.width
                        wrapMode: Text.Wrap
                        color: Theme.faint
                        text: (playback.lyricsFrom === "the file's tags" ? qsTr("From the file's tags")
                               : playback.lyricsFrom === "LRCLIB" ? qsTr("Found in LRCLIB and kept by Arietta")
                               : qsTr("From %1, beside the file").arg(playback.lyricsFrom)) +
                              (playback.lyricsTimed ? "" : " · " + qsTr("without times, so the lines are not followed"))
                    }
                    // Where a file's times are off: all lines a little sooner or later (kept for the song).
                    Flow {
                        width: parent.width
                        visible: playback.lyricsTimed
                        spacing: 8
                        RowWord {
                            color: Theme.faint
                            text: playback.lyricsShift === 0 ? qsTr("The lines come as the file says")
                                  : playback.lyricsShift > 0 ? qsTr("The lines come %1 s later than the file says").arg(playback.lyricsShift.toLocaleString(Qt.locale(), "f", 2))
                                  : qsTr("The lines come %1 s sooner than the file says").arg((-playback.lyricsShift).toLocaleString(Qt.locale(), "f", 2))
                        }
                        TextButton {
                            text: qsTr("sooner")
                            name: qsTr("The lines a quarter of a second sooner")
                            onClicked: playback.shiftLyrics(-0.25)
                        }
                        TextButton {
                            text: qsTr("later")
                            name: qsTr("The lines a quarter of a second later")
                            onClicked: playback.shiftLyrics(0.25)
                        }
                        TextButton {
                            visible: playback.lyricsShift !== 0
                            text: qsTr("as the file says")
                            onClicked: playback.shiftLyrics(0)
                        }
                    }
                    Row {
                        visible: playback.lyricsFrom === "LRCLIB"
                        spacing: 8
                        TextButton {
                            text: qsTr("Forget these words")
                            onClicked: lyricsLookup.forget()
                        }
                    }
                }
                delegate: Item {
                    id: line
                    required property var modelData
                    required property int index
                    readonly property bool sung: line.modelData.at >= 0 && line.modelData.at === words.sungAt
                    width: words.width - 12
                    // A line with nothing to sing is a breath between two verses.
                    height: line.modelData.text.length > 0 ? lineText.implicitHeight + 10 : 14
                    Accessible.role: Accessible.ListItem
                    Accessible.name: line.modelData.text || qsTr("Lyrics")
                    Rectangle {
                        anchors.fill: parent
                        visible: lineArea.containsMouse && line.modelData.at >= 0
                        color: Theme.raised
                    }
                    Text {
                        textFormat: Text.PlainText
                        id: lineText
                        Accessible.ignored: true
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.leftMargin: 6
                        anchors.rightMargin: 6
                        anchors.verticalCenter: parent.verticalCenter
                        text: line.modelData.text
                        color: !playback.lyricsTimed ? Theme.paper : line.sung ? Theme.paper : line.modelData.at >= 0 && line.modelData.at < words.sungAt ? Theme.faint : Theme.dim
                        font.pixelSize: Theme.normal + 3
                        font.weight: line.sung ? Font.DemiBold : Font.Normal
                        wrapMode: Text.Wrap
                    }
                    // keys: the place in the track (the seek bar, Shift+Left and Shift+Right); a line is the pointer's shortcut to it
                    MouseArea {
                        id: lineArea
                        anchors.fill: parent
                        hoverEnabled: true
                        enabled: line.modelData.at >= 0 && (playback.playing || playback.waiting)
                        cursorShape: Qt.PointingHandCursor
                        onClicked: {
                            words.held = false
                            letGo.stop()
                            playback.seek(line.modelData.at)
                        }
                    }
                }
                // The line being sung is the list's current one, which the list keeps near its
                // middle by itself (it knows how tall the lines are; working out a place to
                // scroll to from outside went wrong where lines were not laid out yet).
                currentIndex: -1
                highlightFollowsCurrentItem: true
                highlightRangeMode: ListView.ApplyRange
                preferredHighlightBegin: height * 0.36
                preferredHighlightEnd: height * 0.64
                highlightMoveDuration: 280
                highlightMoveVelocity: -1
                // Moved by hand: left alone until nothing has moved it for a while.
                onMovementStarted: { held = true; letGo.stop() }
                onMovementEnded: letGo.restart()
                Timer {
                    id: letGo
                    interval: 5000
                    onTriggered: {
                        words.held = false
                        words.currentIndex = -1          // so that the line is brought back though it is the same one
                        words.follow()
                    }
                }
                function follow() {
                    if (held || footHasKeys()) return
                    currentIndex = playback.lyricsTimed && playback.lyricLine < count ? playback.lyricLine : -1
                }
                onVisibleChanged: follow()
                onCountChanged: { held = false; letGo.stop(); follow() }
                Connections {
                    target: playback
                    function onLyricLineChanged() { words.follow() }
                }
            }
        }
    }

    // The steps of the way: the file, the stages, the device.
    function steps() {
        const list = [{ kind: "file", stage: "file", label: qsTr("the file"), text: playback.sourceWords, last: false }]
        const stages = playback.pathStages
        const kinds = playback.pathKinds
        for (let i = 0; i < stages.length; ++i) list.push({ kind: "stage", stage: kinds[i] || "", label: qsTr("Arietta"), text: stages[i], last: false })
        // Arietta's own volume, applied as the samples leave for the device: a change it makes too.
        const volume = playback.ownVolume
        if (volume.length > 0) list.push({ kind: "stage", stage: "", label: qsTr("Arietta"), text: volume, last: false })
        // "Everything equally loud" on, and this track left at its own level: why (with nothing
        // else done, in the same step; else a step of its own).
        const notLevelled = playback.notLevelled.length > 0 ? qsTr("not levelled: %1").arg(playback.notLevelled) : ""
        if (stages.length === 0 && volume.length === 0) list.push({ kind: "stage", stage: notLevelled.length > 0 ? "level" : "", label: qsTr("Arietta"), text: notLevelled.length > 0 ? qsTr("changes nothing (%1)").arg(notLevelled) : qsTr("changes nothing"), last: false })
        if ((stages.length > 0 || volume.length > 0) && notLevelled.length > 0) list.push({ kind: "stage", stage: "level", label: qsTr("Arietta"), text: notLevelled, last: false })
        list.push({ kind: "device", stage: "device", label: qsTr("from there"), text: playback.devicePath, last: true })
        return list
    }
    // Where a step of the way leads (as Roon's signal path does): to the setting behind it, by the
    // kind the engine names (Processor::kind), never by its words. "" where it leads nowhere.
    function leadOf(stage) {
        if (stage === "file") return playback.albumId > 0 ? "album" : page.discHere ? "disc" : ""
        if (stage === "eq") return "eq"
        if (["level", "crossfeed", "mono", "correction", "speed", "crossfade", "deemphasis", "downmix"].indexOf(stage) >= 0) return "sound"
        if (["resample", "to-dsd", "dsd-to-pcm", "dither", "arrange", "device"].indexOf(stage) >= 0) return "output"
        return ""
    }
    function follow(stage) {
        const lead = leadOf(stage)
        if (lead === "album" || lead === "disc") ApplicationWindow.window.openPlayed()
        else if (lead === "eq") ApplicationWindow.window.openEq()
        else if (lead.length > 0) ApplicationWindow.window.showSettings(lead)
    }
    function leadWords(lead) {
        return lead === "album" ? qsTr("Opens the album") : lead === "disc" ? qsTr("Opens the CD") : lead === "eq" ? qsTr("Opens the equaliser")
             : lead === "sound" ? qsTr("Opens Settings, Sound") : lead === "output" ? qsTr("Opens Settings, Output") : ""
    }
    // The five entries of the queue behind the one that plays.
    function coming() {
        const list = []
        const queue = playback.queue
        const at = playback.currentIndex
        if (at < 0) return list
        for (let i = at + 1; i < queue.count && list.length < 5; ++i)
            list.push({ entry: queue.value(i, "entryId"), title: queue.value(i, "title"), artist: queue.value(i, "artist") })
        return list
    }
    // The queue is a list of its own: when it changes, what comes next is read anew.
    Connections {
        target: playback
        function onQueueChanged() { nextList.model = page.coming() }
        function onTrackChanged() { nextList.model = page.coming() }
    }
}
