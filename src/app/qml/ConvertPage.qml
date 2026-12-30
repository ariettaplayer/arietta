// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Dialogs
import QtQuick.Layouts

// Music written as files of another kind (convert.h): an album or a playlist as Opus for a phone,
// as MP3 for a car, DSD as FLAC for a player that has no DSD. Into a folder of the listener's,
// each album in a folder of its own, with the library's names and the album's picture; a playlist
// also gets an M3U file beside them. Files that are there already are left, unless asked. The
// folder keeps a record of what was made in it, so writing again makes only what is new or
// changed, and can remove what was made for this and is no longer part of it (in step: a card
// for a player that follows a playlist). The choices are kept between times (the setting "convert").
Item {
    id: page
    property var what: ({})            // {albumId, otherForm}, {playlistId} or {tracks: [ids]}
    readonly property string heading: qsTr("Written as other files")
    readonly property string ownPicture: what.albumId > 0 ? library.coverOfAlbum(what.albumId) : ""      // (the window is in its colour)
    readonly property var about: library.convertWhat(what)
    readonly property var kinds: library.convertKinds()
    property var chosen: Object.assign({ kind: "flac", kbps: 0, rate: 0, bits: 0, stereo: false, folder: "", inStep: false }, playback.setting("convert", {}))
    readonly property var kind: kinds.find(k => k.id === chosen.kind) ?? kinds[0]
    readonly property var becomes: library.convertBecomes(what, chosen)
    // What came of the last writing is shown for what was written alone.
    readonly property var job: library.converting.state === "working" || library.convertedFor(what) ? library.converting : ({})
    readonly property bool working: job.state === "working"
    property bool again: false
    // What writing would do in the folder chosen, asked again after each choice and each job. It
    // is worked out in a thread (a question to the disk for each track), and comes when it is there.
    readonly property var planned: page.working ? [] : library.convertPlanned
    function lookAtPlan() {
        if (!page.working) library.lookAtConvertPlan(page.what, Object.assign({ again: page.again }, page.chosen))
    }
    onChosenChanged: lookAtPlan()
    onAgainChanged: lookAtPlan()
    onWorkingChanged: lookAtPlan()
    Component.onCompleted: lookAtPlan()

    function choose(key, value) {
        const c = Object.assign({}, chosen)
        c[key] = value
        if (key === "kind") c.kbps = 0
        chosen = c
        playback.setSetting("convert", c)
    }
    // The bit rates offered for each lossy kind; 0 is the kind's usual one.
    readonly property var rates: ({
        opus: [{ value: 96, text: qsTr("%1 kbit/s").arg(96) }, { value: 128, text: qsTr("%1 kbit/s").arg(128) }, { value: 0, text: qsTr("%1 kbit/s").arg(160) }, { value: 256, text: qsTr("%1 kbit/s").arg(256) }],
        aac: [{ value: 128, text: qsTr("%1 kbit/s").arg(128) }, { value: 192, text: qsTr("%1 kbit/s").arg(192) }, { value: 0, text: qsTr("%1 kbit/s").arg(256) }, { value: 320, text: qsTr("%1 kbit/s").arg(320) }],
        mp3: [{ value: 0, text: qsTr("Variable, the best") }, { value: 192, text: qsTr("%1 kbit/s").arg(192) }, { value: 256, text: qsTr("%1 kbit/s").arg(256) }, { value: 320, text: qsTr("%1 kbit/s").arg(320) }]
    })
    function folderText(url) {
        const s = String(url)
        if (!s.startsWith("file://")) return s
        // (On Windows "file:///C:/Music" is C:/Music, and "file://nas/music" is //nas/music.)
        const place = decodeURIComponent(s.slice(7))
        return /^\/[A-Za-z]:/.test(place) ? place.slice(1) : place.startsWith("/") ? place : "//" + place
    }

    FolderDialog {
        id: folderChooser
        title: qsTr("Where the files are to go")
        onAccepted: page.choose("folder", String(selectedFolder))
    }

    Flickable {
        id: flick
        anchors.fill: parent
        anchors.margins: Theme.edge
        anchors.topMargin: 16
        contentHeight: all.implicitHeight + 24
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

        ColumnLayout {
            id: all
            width: flick.width - 14
            spacing: 10

            Label2 {
                Layout.fillWidth: true
                text: qsTr("“%1”: %n track(s)", "", page.about.tracks ?? 0).arg(page.about.name ?? "")
                color: Theme.paper
                font.pixelSize: Theme.normal
            }
            Label2 {
                Layout.fillWidth: true
                Layout.maximumWidth: 860
                wrapMode: Text.WordWrap
                text: qsTr("Each track becomes a file of the kind chosen, in a folder of its album (“Artist/Album/01 Title”), with the names Arietta has for it and the album's picture. The music itself stays where it is, as it is.")
            }

            Label2 { Layout.topMargin: 12; text: qsTr("Kind of file"); caps: true; color: Theme.signal }
            Flow {
                Layout.fillWidth: true
                spacing: 8
                Repeater {
                    model: page.kinds
                    TextButton {
                        choice: true
                        required property var modelData
                        text: modelData.name
                        lit: page.kind.id === modelData.id
                        enabledNow: modelData.can && !page.working
                        onClicked: page.choose("kind", modelData.id)
                    }
                }
            }
            Label2 {
                Layout.fillWidth: true
                Layout.maximumWidth: 860
                wrapMode: Text.WordWrap
                text: !page.kind.can ? qsTr("This FFmpeg cannot make %1 files.").arg(page.kind.name)
                    : page.kind.lossless ? qsTr("Lossless: what a player decodes from it is the music as it goes in, sample for sample.")
                    : qsTr("Lossy: smaller files that sound nearly the same; in two channels, at 48 kHz at most.")
            }

            // Lossy: how many bits a second.
            SettingRow {
                visible: !page.kind.lossless
                title: qsTr("Bit rate")
                titleWidth: 200
                Repeater {
                    model: page.rates[page.kind.id] ?? []
                    TextButton {
                        choice: true
                        required property var modelData
                        text: modelData.text
                        lit: (page.chosen.kbps ?? 0) === modelData.value
                        enabledNow: !page.working
                        onClicked: page.choose("kbps", modelData.value)
                    }
                }
            }
            // Lossless: rate, bits and channels.
            SettingRow {
                visible: page.kind.lossless
                title: qsTr("Highest rate")
                titleWidth: 200
                Repeater {
                    model: [{ value: 0, text: qsTr("As the music has it") }, { value: 96000, text: qsTr("%1 kHz").arg(96) }, { value: 48000, text: qsTr("%1 kHz").arg(48) }]
                    TextButton {
                        choice: true
                        required property var modelData
                        text: modelData.text
                        lit: (page.chosen.rate ?? 0) === modelData.value
                        enabledNow: !page.working
                        onClicked: page.choose("rate", modelData.value)
                    }
                }
            }
            SettingRow {
                visible: page.kind.lossless
                title: qsTr("Bits")
                titleWidth: 200
                Repeater {
                    model: [{ value: 0, text: qsTr("As the music has them") }, { value: 24, text: qsTr("%1 bits").arg(24) }, { value: 16, text: qsTr("%1 bits").arg(16) }]
                    TextButton {
                        choice: true
                        required property var modelData
                        text: modelData.text
                        lit: (page.chosen.bits ?? 0) === modelData.value
                        enabledNow: !page.working
                        onClicked: page.choose("bits", modelData.value)
                    }
                }
            }
            SettingRow {
                visible: page.kind.lossless
                title: qsTr("Channels")
                titleWidth: 200
                TextButton { choice: true; text: qsTr("As the music has them"); lit: !page.chosen.stereo; enabledNow: !page.working; onClicked: page.choose("stereo", false) }
                TextButton { choice: true; text: qsTr("Mixed down to stereo"); lit: page.chosen.stereo === true; enabledNow: !page.working; onClicked: page.choose("stereo", true) }
            }
            Label2 {
                visible: page.kind.lossless
                Layout.fillWidth: true
                Layout.maximumWidth: 860
                wrapMode: Text.WordWrap
                text: qsTr("A lower rate is reached by halving where it can (88.2 kHz becomes 44.1); fewer bits are made with dither. DSD becomes PCM at 88.2 kHz from DSD64, with Arietta's own filter.")
            }
            Label2 {
                visible: (page.about.lossy ?? 0) > 0
                Layout.fillWidth: true
                Layout.maximumWidth: 860
                wrapMode: Text.WordWrap
                text: page.kind.lossless ? qsTr("Of these, %n track(s) are lossy already: in a lossless file they sound as they did, and take more room.", "", page.about.lossy ?? 0)
                                         : qsTr("Of these, %n track(s) are lossy already: made lossy again, they lose a little more.", "", page.about.lossy ?? 0)
                color: Theme.paper
            }
            Repeater {
                model: page.becomes
                Label2 {
                    required property var modelData
                    Layout.fillWidth: true
                    text: modelData
                    color: Theme.paper
                }
            }

            Label2 { Layout.topMargin: 12; text: qsTr("Where to"); caps: true; color: Theme.signal }
            RowLayout {
                Layout.fillWidth: true
                spacing: 8
                TextButton { text: qsTr("Choose a folder"); enabledNow: !page.working; onClicked: folderChooser.open() }
                Label2 {
                    Layout.fillWidth: true
                    text: page.chosen.folder ? page.folderText(page.chosen.folder) : qsTr("No folder chosen yet")
                    color: page.chosen.folder ? Theme.paper : Theme.dim
                }
            }
            SettingRow {
                title: qsTr("Files that are there already")
                titleWidth: 200
                TextButton { choice: true; text: qsTr("Are left as they are"); lit: !page.again; enabledNow: !page.working; onClicked: page.again = false }
                TextButton { choice: true; text: qsTr("Are made again"); lit: page.again; enabledNow: !page.working; onClicked: page.again = true }
            }
            // Tracks chosen in a list are no album or playlist the folder could be kept in step with.
            SettingRow {
                visible: page.what.tracks === undefined
                title: qsTr("Made here before for this, and no longer part of it")
                titleWidth: 200
                TextButton { choice: true; text: qsTr("Is left as it is"); lit: page.chosen.inStep !== true; enabledNow: !page.working; onClicked: page.choose("inStep", false) }
                TextButton { choice: true; text: qsTr("Is removed"); lit: page.chosen.inStep === true; enabledNow: !page.working; onClicked: page.choose("inStep", true) }
            }
            Label2 {
                Layout.fillWidth: true
                Layout.maximumWidth: 720
                wrapMode: Text.WordWrap
                color: Theme.dim
                text: qsTr("Arietta notes in the folder what it made there. Written again, only what is new or has changed is made, so a card for a player or a folder for a phone can follow a playlist. A file Arietta did not make, or that was changed since, is never removed.")
            }
            Label2 {
                visible: library.convertPlanning && !page.working && (page.chosen.folder ?? "") !== ""
                color: Theme.dim
                text: qsTr("Looking at the folder…")
            }
            Repeater {
                model: page.planned
                Label2 {
                    required property var modelData
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    text: modelData
                }
            }

            Flow {
                Layout.fillWidth: true
                Layout.topMargin: 12
                spacing: 8
                TextButton {
                    text: qsTr("Write the files")
                    strong: true
                    enabledNow: !page.working && page.kind.can && (page.chosen.folder ?? "") !== "" && (page.about.tracks ?? 0) > 0
                    onClicked: library.convert(page.what, Object.assign({ again: page.again }, page.chosen))
                }
                TextButton { visible: page.working; text: qsTr("Stop"); onClicked: library.stopConvert() }
                TextButton {
                    visible: page.job.state === "done" && (page.job.made ?? 0) + (page.job.kept ?? 0) > 0
                    text: qsTr("Open the folder")
                    onClicked: Qt.openUrlExternally(page.job.folderUrl)
                }
            }
            Label2 {
                visible: page.working
                Layout.fillWidth: true
                text: (page.job.done ?? 0) < (page.job.total ?? 0) ? qsTr("Track %1 of %2").arg((page.job.done ?? 0) + 1).arg(page.job.total ?? 0) + ((page.job.current ?? "") !== "" ? "  ·  " + page.job.current : "")
                                                                  : qsTr("Finishing")
                color: Theme.signal
            }
            ColumnLayout {
                visible: page.job.state === "done"
                Layout.fillWidth: true
                spacing: 4
                Label2 {
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    text: qsTr("%n file(s) made.", "", page.job.made ?? 0) + ((page.job.kept ?? 0) > 0 ? " " + qsTr("%n file(s) were there already and are left as they are.", "", page.job.kept ?? 0) : "")
                          + ((page.job.removed ?? 0) > 0 ? " " + qsTr("%n file(s) made here before and no longer part of it were removed.", "", page.job.removed ?? 0) : "")
                          + (page.job.cancelled ? " " + qsTr("Stopped before the end; the files made are whole.") : "")
                    color: Theme.paper
                }
                Label2 {
                    visible: (page.job.playlist ?? "") !== ""
                    Layout.fillWidth: true
                    text: qsTr("The playlist: %1").arg(page.job.playlist ?? "")
                }
                Repeater {
                    model: page.job.problems ?? []
                    Label2 {
                        required property var modelData
                        Layout.fillWidth: true
                        wrapMode: Text.WordWrap
                        text: qsTr("Not made: %1").arg(modelData)
                        color: Theme.signal
                    }
                }
                Repeater {
                    model: page.job.notes ?? []
                    Label2 {
                        required property var modelData
                        Layout.fillWidth: true
                        wrapMode: Text.WordWrap
                        text: modelData
                    }
                }
            }
            Item { Layout.preferredHeight: 12 }
        }
    }
}
