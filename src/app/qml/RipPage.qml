// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Dialogs
import QtQuick.Layouts

// The CD in the drive ripped (ripper.h): each track read once where AccurateRip or the CUETools
// database prove it right, and read again with the drive's cache emptied where they do not; a
// sector that came two ways is read until one way comes three times. Into a folder of the
// listener's, as "Artist/Album/01 Title", with a cue sheet and a log. The choices are kept
// between times (the setting "rip").
Item {
    id: page
    readonly property string heading: qsTr("Rip the CD")
    readonly property bool ofDisc: true          // in the colour of the disc's picture (Main.qml)
    readonly property var kinds: library.convertKinds()
    property var chosen: Object.assign({ kind: "flac", kbps: 0, folder: "", oneFile: false, testAll: false, once: false, hiddenTrack: true, check: true }, playback.setting("rip", {}))
    readonly property var kind: kinds.find(k => k.id === chosen.kind) ?? kinds[0]
    // What came of the last rip is shown for its disc alone (or with none in the drive).
    readonly property var job: ripper.state.state === "working" || !discs.present || (ripper.state.disc ?? discs.discId) === discs.discId ? ripper.state : ({})
    readonly property bool working: job.state === "working"
    readonly property string folder: (chosen.folder ?? "") !== "" ? chosen.folder : ripper.usualFolder()
    // Read once: as chosen, or while a rip runs as switched for it (which is not kept for the next).
    readonly property bool once: working ? job.once === true : chosen.once === true
    // The drive reads this disc slower than the music plays: most likely it is damaged.
    readonly property bool slow: working && (job.pace ?? 0) > 0 && job.pace < 1

    function choose(key, value) {
        const c = Object.assign({}, chosen)
        c[key] = value
        if (key === "kind") c.kbps = 0
        chosen = c
        playback.setSetting("rip", c)
    }
    function folderText(url) {
        const s = String(url)
        if (!s.startsWith("file://")) return s
        // (On Windows "file:///C:/Music" is C:/Music, and "file://nas/music" is //nas/music.)
        const place = decodeURIComponent(s.slice(7))
        return /^\/[A-Za-z]:/.test(place) ? place.slice(1) : place.startsWith("/") ? place : "//" + place
    }
    function chooseReading(how) {
        if (working) {
            ripper.readOnce(how === "once")
            return
        }
        const c = Object.assign({}, chosen)
        c.once = how === "once"
        if (how !== "once") c.testAll = how === "twice"
        chosen = c
        playback.setSetting("rip", c)
    }
    // What the rip is doing, in words.
    function doing() {
        const t = job.track ?? 0
        const name = t === 0 ? qsTr("the music hidden before track 1") : qsTr("track %1").arg(t)
        switch (job.stage) {
        case "drive": return qsTr("Trying how this drive is best read (once)")
        case "table": return qsTr("Reading the disc's table")
        case "accuraterip": return qsTr("Asking AccurateRip")
        case "ctdb": return qsTr("Asking the CUETools database")
        case "offset": return qsTr("Finding the drive's read offset")
        case "codes": return qsTr("Reading the tracks' codes (ISRC)")
        case "reading": return qsTr("Reading %1").arg(name)
        case "checking": return qsTr("Reading the ends of %1 again (the databases prove the rest)").arg(name)
        case "again": return qsTr("Reading %1 again, to compare").arg(name)
        case "settling": return job.once ? qsTr("Reading what the drive doubted in %1").arg(name) : qsTr("Reading what differed in %1").arg(name)
        case "repairing": return qsTr("Putting the rip right with the CUETools database's parity")
        }
        return ""
    }
    function verdictText(r) {
        if (r.verdict === "accurate") {
            const proof = []
            if (r.ar > 0) proof.push(qsTr("AccurateRip, %n rip(s)", "", r.ar))
            if (r.ctdb > 0) proof.push(qsTr("CUETools database, %n rip(s)", "", r.ctdb))
            return qsTr("Accurate") + (proof.length ? " (" + proof.join(", ") + ")" : "")
        }
        if (r.verdict === "repaired") return qsTr("Repaired with the CUETools database (%n sample(s) put right), and then accurate", "", r.repaired)
        const asked = page.job.databases ?? "asked"
        if (r.verdict === "agreed") return asked === "off" ? qsTr("Read twice, alike; no database was asked") : asked === "unreached" ? qsTr("Read twice, alike; no database could be reached")
                                                                                                             : qsTr("Read twice, alike; no database knows it")
        if (r.verdict === "once" && (r.ar > 0 || r.ctdb > 0)) return qsTr("Proved by the databases, but for sectors at the end of the disc that were read once for certain")
        if (r.verdict === "once") return asked === "off" ? qsTr("Read once, every doubt settled; no database was asked")
                                       : asked === "unreached" ? qsTr("Read once, every doubt settled; no database could be reached") : qsTr("Read once, every doubt settled; no database knows it")
        if (r.verdict === "unproven") return qsTr("Mended with the CUETools database (%n sample(s) put right) as far as its parity reaches, but not proven: the log says where", "", r.repaired)
        if (r.verdict === "doubtful") return qsTr("Doubtful: the log says where")
        return qsTr("Not finished")
    }

    FolderDialog {
        id: folderChooser
        title: qsTr("Where the rip is to go")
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

            RowLayout {
                Layout.fillWidth: true
                spacing: 14
                Label2 {
                    Layout.fillWidth: true
                    text: (discs.title !== "" ? discs.title : qsTr("Audio CD")) + (discs.artist !== "" ? "  ·  " + discs.artist : "") + "  ·  " + qsTr("%n track(s)", "", discs.tracks.length)
                    color: Theme.paper
                    font.pixelSize: Theme.normal
                    elide: Text.ElideRight
                }
                // The names the files will have: wrong or none, they are typed first.
                TextButton { visible: !page.working; text: qsTr("Change the names"); onClicked: ApplicationWindow.window.openDiscNames() }
            }
            Label2 {
                Layout.fillWidth: true
                Layout.maximumWidth: 860
                wrapMode: Text.WordWrap
                text: qsTr("Each track is read and compared with what other people's drives read from the same pressing (AccurateRip and the CUETools database). Where they prove it right, it is read once; where they do not, it is read again with the drive's cache emptied, and a sector that came two ways is read until one way comes three times. The names are those the CD page shows.")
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
                    : page.kind.lossless ? qsTr("Lossless: the CD's samples as they are.")
                    : qsTr("Lossy: smaller files that sound nearly the same, but not the CD's samples. The checks are made on what was read, before it is made lossy.")
            }
            RowLayout {
                Layout.fillWidth: true
                spacing: 8
                Label2 { text: qsTr("Files"); Layout.preferredWidth: 200 }
                Flow {
                    Layout.fillWidth: true
                    spacing: 8
                    TextButton { choice: true; text: qsTr("One for each track"); lit: page.chosen.oneFile !== true; enabledNow: !page.working; onClicked: page.choose("oneFile", false) }
                    TextButton { choice: true; text: qsTr("The whole disc in one, with a cue sheet"); lit: page.chosen.oneFile === true; enabledNow: !page.working; onClicked: page.choose("oneFile", true) }
                }
            }
            RowLayout {
                Layout.fillWidth: true
                spacing: 8
                Label2 { text: qsTr("Reading"); Layout.preferredWidth: 200 }
                Flow {
                    Layout.fillWidth: true
                    spacing: 8
                    // While a rip runs, only "once" and the way it began with can be switched to.
                    TextButton { choice: true; text: qsTr("Again where unproved"); lit: !page.once && page.chosen.testAll !== true; enabledNow: !page.working || page.chosen.testAll !== true; onClicked: page.chooseReading("unproved") }
                    TextButton { choice: true; text: qsTr("Every track twice"); lit: !page.once && page.chosen.testAll === true; enabledNow: !page.working || page.chosen.testAll === true; onClicked: page.chooseReading("twice") }
                    TextButton { choice: true; text: qsTr("Once"); lit: page.once; onClicked: page.chooseReading("once") }
                }
            }
            Label2 {
                visible: page.once
                Layout.fillWidth: true
                Layout.maximumWidth: 860
                wrapMode: Text.WordWrap
                color: Theme.dim
                text: qsTr("For a damaged disc the drive reads slowly: no track is read a second time. The sectors the drive flags or cannot give, and those in which the music breaks off into silence, are read again until they agree; a sector the drive reads wrongly without saying so goes unseen, unless a database knows the track.")
            }
            RowLayout {
                Layout.fillWidth: true
                spacing: 8
                Label2 { text: qsTr("Music hidden before track 1"); Layout.preferredWidth: 200; wrapMode: Text.WordWrap }
                Flow {
                    Layout.fillWidth: true
                    spacing: 8
                    TextButton { choice: true; text: qsTr("Is ripped as track 0"); lit: page.chosen.hiddenTrack !== false; enabledNow: !page.working; onClicked: page.choose("hiddenTrack", true) }
                    TextButton { choice: true; text: qsTr("Is left out"); lit: page.chosen.hiddenTrack === false; enabledNow: !page.working; onClicked: page.choose("hiddenTrack", false) }
                }
            }
            RowLayout {
                Layout.fillWidth: true
                spacing: 8
                Label2 { text: qsTr("The databases"); Layout.preferredWidth: 200 }
                Flow {
                    Layout.fillWidth: true
                    spacing: 8
                    TextButton { choice: true; text: qsTr("Are asked"); lit: page.chosen.check !== false; enabledNow: !page.working; onClicked: page.choose("check", true) }
                    TextButton { choice: true; text: qsTr("Are not asked"); lit: page.chosen.check === false; enabledNow: !page.working; onClicked: page.choose("check", false) }
                }
            }
            Label2 {
                Layout.fillWidth: true
                Layout.maximumWidth: 860
                wrapMode: Text.WordWrap
                color: Theme.dim
                text: page.chosen.check !== false ? qsTr("They are asked by the disc's table of contents, which is the same for every copy of the pressing; nothing else is sent.")
                         : page.once ? qsTr("Without them nothing proves a track; the rip cannot be compared with anybody else's.")
                                                  : qsTr("Without them nothing proves a track, so every track is read twice; the rip cannot be compared with anybody else's.")
            }

            Label2 { Layout.topMargin: 12; text: qsTr("Where to"); caps: true; color: Theme.signal }
            RowLayout {
                Layout.fillWidth: true
                spacing: 8
                TextButton { text: qsTr("Choose a folder"); enabledNow: !page.working; onClicked: folderChooser.open() }
                Label2 {
                    Layout.fillWidth: true
                    text: page.folderText(page.folder)
                    color: Theme.paper
                    elide: Text.ElideMiddle
                }
            }
            Label2 {
                Layout.fillWidth: true
                Layout.maximumWidth: 860
                wrapMode: Text.WordWrap
                color: Theme.dim
                text: qsTr("If it is one of the library's folders, the album comes into the library by itself.")
            }

            Flow {
                Layout.fillWidth: true
                Layout.topMargin: 12
                spacing: 8
                TextButton {
                    text: qsTr("Rip")
                    strong: true
                    enabledNow: !page.working && page.kind.can && discs.present
                    onClicked: ripper.start(Object.assign({}, page.chosen, { folder: page.folder }))
                }
                TextButton { visible: page.working; text: qsTr("Stop"); onClicked: ripper.stop() }
                TextButton {
                    visible: (page.job.state === "done" || page.job.state === "stopped") && (page.job.folderUrl ?? "") !== ""
                    text: qsTr("Open the folder")
                    onClicked: Qt.openUrlExternally(page.job.folderUrl)
                }
            }

            // At work: what, and how far.
            ColumnLayout {
                visible: page.working
                Layout.fillWidth: true
                Layout.maximumWidth: 860
                spacing: 6
                Label2 { Layout.fillWidth: true; text: page.doing(); color: Theme.signal; elide: Text.ElideRight }
                Rectangle {
                    Layout.fillWidth: true
                    Layout.preferredHeight: 4
                    color: Theme.line
                    Accessible.role: Accessible.ProgressBar
                    Accessible.name: qsTr("How far the rip is")
                    Rectangle { width: parent.width * (page.job.part ?? 0); height: parent.height; color: Theme.signal }
                }
                Label2 {
                    visible: (page.job.left ?? -1) >= 0 || (page.job.pace ?? 0) > 0
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    color: Theme.dim
                    text: [(page.job.left ?? -1) >= 0 ? qsTr("About %1 left").arg(library.lengthText(page.job.left)) : "",
                           (page.job.pace ?? 0) > 0 ? qsTr("the drive reads this disc at %1 times the music's pace").arg(Number(page.job.pace).toLocaleString(Qt.locale(), "f", page.job.pace < 10 ? 1 : 0)) : ""]
                          .filter(s => s !== "").join("  ·  ")
                }
                // A drive slower than the music: the second reading is most of what is left.
                Label2 {
                    visible: page.slow && !page.once
                    Layout.fillWidth: true
                    Layout.topMargin: 6
                    wrapMode: Text.WordWrap
                    color: Theme.paper
                    text: qsTr("The drive reads this disc slowly, most likely because it is damaged. Reading once from now on leaves out the second reading of every track the databases do not prove: the sectors the drive doubts are still read until they agree, but a sector it reads wrongly without saying so goes unseen.")
                }
                TextButton { visible: page.slow && !page.once; text: qsTr("Read once from now on"); onClicked: ripper.readOnce(true) }
            }

            // Over: each track, then the log.
            Label2 {
                visible: page.job.state === "failed" || (page.job.problem ?? "") !== ""
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
                text: qsTr("The CD could not be ripped: %1").arg(page.job.problem ?? "")
                color: Theme.signal
            }
            Label2 {
                visible: page.job.state === "stopped"
                Layout.fillWidth: true
                text: (page.job.folder ?? "") === "" ? qsTr("Stopped before any track was read.") : qsTr("Stopped. The tracks ripped before are whole; the log says how far it got.")
                color: Theme.paper
            }
            Label2 {
                visible: page.job.state === "done"
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
                // (Ripper's words: "No errors" only where every track was proved accurate.)
                text: (page.job.summary ?? "")
                      + ((page.job.discInCtdb ?? 0) > 0 ? " " + qsTr("The whole disc is as %n other rip(s) in the CUETools database have it.", "", page.job.discInCtdb ?? 0) : "")
                color: Theme.paper
            }
            Label2 {
                // Music hidden before track 1 that the drive could not give (Ripper's words).
                visible: (page.job.state === "done" || page.job.state === "stopped") && (page.job.pregap ?? "") !== ""
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
                text: page.job.pregap ?? ""
                color: Theme.signal
            }
            Label2 {
                visible: (page.job.state === "done" || page.job.state === "stopped") && (page.job.folderMeant ?? "") !== ""
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
                text: qsTr("Ripped into %1, since %2 holds files of the same names, which a rip never replaces.").arg(page.job.folder ?? "").arg(page.job.folderMeant ?? "")
                color: Theme.paper
            }
            Repeater {
                model: page.job.results ?? []
                RowLayout {
                    required property var modelData
                    Layout.fillWidth: true
                    spacing: 12
                    Label2 { text: modelData.number; Layout.preferredWidth: 30; horizontalAlignment: Text.AlignRight }
                    Label2 {
                        Layout.preferredWidth: 320
                        text: modelData.title !== "" ? modelData.title : modelData.number === 0 ? qsTr("Hidden track") : qsTr("Track %1").arg(modelData.number)
                        color: Theme.paper
                        elide: Text.ElideRight
                    }
                    Label2 {
                        Layout.fillWidth: true
                        text: page.verdictText(modelData) + (modelData.mended ? "  ·  " + qsTr("sectors read again") : "")
                        color: modelData.verdict === "doubtful" || modelData.verdict === "unproven" ? Theme.signal : modelData.verdict === "accurate" || modelData.verdict === "repaired" ? Theme.paper : Theme.dim
                        elide: Text.ElideRight
                    }
                }
            }
            Rectangle {
                visible: (page.job.log ?? "") !== ""
                Layout.fillWidth: true
                Layout.preferredHeight: 360
                Layout.topMargin: 8
                color: Theme.panel
                border.color: Theme.line
                Flickable {
                    id: logFlick
                    anchors.fill: parent
                    anchors.margins: 1
                    clip: true
                    contentWidth: width
                    contentHeight: logText.contentHeight + 22
                    boundsBehavior: Flickable.StopAtBounds
                    ScrollBar.vertical: ScrollBar {}
                    TextEdit {
                        id: logText
                        textFormat: TextEdit.PlainText
                        Accessible.name: qsTr("The log of the rip")
                        activeFocusOnTab: true
                        Keys.onTabPressed: event => { nextItemInFocusChain(true).forceActiveFocus(Qt.TabFocusReason); event.accepted = true }
                        Keys.onBacktabPressed: event => { nextItemInFocusChain(false).forceActiveFocus(Qt.BacktabFocusReason); event.accepted = true }
                        x: 11
                        y: 11
                        width: logFlick.width - 22
                        text: page.job.log ?? ""
                        readOnly: true
                        selectByMouse: true
                        wrapMode: TextEdit.Wrap
                        color: Theme.paper
                        selectionColor: Theme.signal
                        selectedTextColor: Theme.night
                        font.family: "monospace"
                        font.pixelSize: Theme.small
                        Keys.onPressed: event => logEdit.keys(event)
                        EditMenu { id: logEdit }
                    }
                }
            }
            Item { Layout.preferredHeight: 12 }
        }
    }
}
