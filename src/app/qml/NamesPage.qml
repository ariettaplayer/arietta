// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts

// What an album and its tracks are called, to be put right where the files say it wrong or
// not at all. What is typed here is kept in Arietta's library, over what the files say; no
// file is changed (so it works for a disc image as for any other file).
//
// What has been put right can then be written into the files themselves, as a step of its
// own that says beforehand what it will do and is begun by nobody but the listener.
//
// "Look it up" asks a catalogue on the internet what the album and its tracks are called and
// fetches its front cover (lookup_client.h): when the listener asks, and only then. What comes
// back is put into the fields for the listener to look at; nothing is kept before "Keep".
Item {
    id: page
    property var albumId: 0
    readonly property string heading: qsTr("Edit tags")
    readonly property string ownPicture: library.coverOfAlbum(albumId)     // (the window is in its colour)
    signal kept(var albumId)           // done: the album the tracks are in now (its number may be another)

    property var names: ({})           // as the library has them now
    property var typed: ({})           // by track: what was typed where it differs
    property int changes: 0            // so that what depends on `typed` is looked at again
    property bool waiting: false       // kept, and the files are being read again
    property var firstTrack: 0
    // Writing into the files: what it would do (asked for when the listener asks), whether it
    // is under way, and how it went.
    property var plan: null
    property bool askAtOnce: false     // opened with the question about writing already asked (for pictures of the page)
    property bool lookUpAtOnce: false  // also used by Find cover online on the album page
    // Looking the album up: whether what was found is shown, whether its picture is to be the
    // album's, and a count that makes the fields look again at what they hold.
    property bool lookedUp: false
    property bool allEditions: false
    property bool takePicture: false
    property int fills: 0
    readonly property string foundPicture: lookedUp ? (lookup.chosen.picture ?? "") : ""
    property bool rereading: false     // written, and the files are being read again
    property string outcome: ""
    property var outcomeKept: []

    function load() {
        names = library.albumNames(albumId)
        typed = ({})
        changes = 0
        const tracks = names.tracks ?? []
        firstTrack = tracks.length > 0 ? tracks[0].trackId : 0
        album.text = names.album ?? ""
        albumArtist.text = names.albumartist ?? ""
        date.text = names.date ?? ""
        genre.text = names.genre ?? ""
    }
    Component.onCompleted: {
        load()
        if (askAtOnce) library.lookAtNames(albumId)
        if (lookUpAtOnce) lookUp()
    }
    Component.onDestruction: lookup.clear()

    function lookUp() {
        lookedUp = true
        takePicture = false
        lookup.find(albumId, album.text, albumArtist.text)
    }
    // What the edition looked at says goes into the fields, for the listener to look at and keep.
    function takeNames() {
        const found = lookup.chosen
        if (!found.tracks) return
        if ((found.title ?? "").length > 0) album.text = found.title
        if ((found.artist ?? "").length > 0) albumArtist.text = found.artist
        if ((found.year ?? "").length > 0) date.text = found.year
        if (genre.text.trim().length === 0 && (found.genre ?? "").length > 0) genre.text = found.genre
        const mine = names.tracks ?? []
        for (const theirs of found.tracks) {
            const own = mine.find(m => m.trackId === theirs.trackId)
            if (!theirs.found || !own) continue
            if (theirs.title.length > 0) type(theirs.trackId, "title", theirs.title, own.title)
            if (theirs.artist.length > 0) type(theirs.trackId, "artist", theirs.artist, own.artist)
            if (theirs.number > 0) type(theirs.trackId, "track", String(theirs.number), own.track > 0 ? String(own.track) : "")
        }
        fills += 1
        if (foundPicture.length > 0) takePicture = true
    }

    // What a track's field holds: what was typed, or what the library says.
    function valueOf(track, field, otherwise) {
        const mine = typed[track]
        return mine !== undefined && mine[field] !== undefined ? mine[field] : otherwise
    }
    function type(track, field, value, original) {
        let mine = typed[track] ?? {}
        if (value === original) delete mine[field]
        else mine[field] = value
        if (Object.keys(mine).length === 0) delete typed[track]
        else typed[track] = mine
        changes += 1
    }
    // Whether a field says something else than the library does: spaces typed around a name are
    // none of it, but those the files have there (a no-break space, which trim() takes away and the
    // library keeps) are no change of the listener's, and can be taken out.
    function differs(text, was) { return text !== (was ?? "") && text.trim() !== (was ?? "") }
    // The album's own fields that differ. A title cannot be taken away, only changed.
    function albumChanges() {
        const out = {}
        if (album.text.trim().length > 0 && differs(album.text, names.album)) out.album = album.text
        if (differs(albumArtist.text, names.albumartist)) out.albumartist = albumArtist.text
        if (differs(date.text, names.date)) out.date = date.text
        if (differs(genre.text, names.genre)) out.genre = genre.text
        return out
    }
    function trackChanges() {
        const out = []
        for (const track in typed) {
            const mine = Object.assign({}, typed[track])
            if (mine.title !== undefined && mine.title.trim().length === 0) delete mine.title
            if (Object.keys(mine).length === 0) continue
            mine.trackId = parseInt(track)
            out.push(mine)
        }
        return out
    }
    readonly property bool anything: changes >= 0 && (Object.keys(albumChanges()).length > 0 || trackChanges().length > 0 || (takePicture && foundPicture.length > 0))

    // What was typed or found and not kept is asked about before the page is left (Main.qml), as
    // an equaliser's changes and a CD's names are; it was gone without a word.
    readonly property bool unkept: anything && !waiting
    readonly property string unkeptWhat: changes >= 0 && (Object.keys(albumChanges()).length > 0 || trackChanges().length > 0)
                                         ? qsTr("The names were changed.") : qsTr("The album's picture was changed.")
    function asItWas() {
        takePicture = false
        load()
    }
    // The number the album has now: names kept, or files read again, make it another one.
    function follow() {
        const here = firstTrack > 0 ? library.albumOfTrack(firstTrack) : 0
        if (here > 0) albumId = here
    }
    function keep() {
        follow()                       // (with the number of before, what was typed would go nowhere)
        if (takePicture && foundPicture.length > 0) lookup.keepPicture(albumId)
        library.correctAlbum(albumId, albumChanges(), trackChanges())
        waiting = true
    }
    Connections {
        target: library
        // The files have been read again: the tracks are where their names put them now.
        function onScanChanged() {
            if (library.scanning) return
            page.follow()
            if (page.rereading) {
                // Written into the files: the page stays, and shows what the files say now.
                page.rereading = false
                page.load()
            } else if (page.waiting) {
                page.waiting = false
                page.kept(page.albumId)
            } else if (!page.anything) {
                // Nothing typed, and the files say something else now: shown.
                const now = library.albumNames(page.albumId)
                if ((now.tracks ?? []).length > 0 && JSON.stringify(now) !== JSON.stringify(page.names)) page.load()
            }
        }
        function onNamesPlanned(album, plan) { if (album === page.albumId) page.plan = plan }
        function onNamesWritten(written, already, kept, stopped) {
            page.plan = null
            page.rereading = true
            page.outcomeKept = kept
            let said = written > 0 ? qsTr("%n file(s) have the names now.", "", written) : qsTr("No file was written.")
            if (already > 0) said += " " + qsTr("%n file(s) said them already.", "", already)
            if (stopped) said += qsTr(" Stopped before the end: the files that were not reached are as they were.")
            if (kept.length > 0) said += " " + qsTr("%n file(s) keep their names in Arietta only:", "", kept.length)
            page.outcome = said
        }
    }

    // The page scrolls as a whole: what a lookup finds can be long, and the tracks below it
    // must not be left with a strip of the window (the first real lookup found twelve
    // editions, and two tracks were to be seen under them).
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

        Flow {
            Layout.fillWidth: true
            spacing: 8
            TextButton { text: qsTr("Keep"); strong: true; enabledNow: page.anything && !page.waiting; onClicked: page.keep() }
            TextButton {
                text: qsTr("As the files say")
                enabledNow: (page.names.corrected ?? 0) > 0 && !page.waiting
                onClicked: {
                    library.uncorrectAlbum(page.albumId)
                    page.waiting = true
                }
            }
            TextButton {
                text: qsTr("Look it up")
                enabledNow: !page.waiting && !lookup.busy
                onClicked: page.lookUp()
            }
            RowWord {
                leftPadding: 12
                visible: page.waiting
                text: qsTr("Reading the files again")
                color: Theme.signal
            }
        }
        Label2 {
            Layout.fillWidth: true
            Layout.maximumWidth: 860
            wrapMode: Text.Wrap
            text: qsTr("What you type here is kept in Arietta's library and goes over what the files say. \"Keep\" changes no file, so other programs see them as before")
                  + ((page.names.corrected ?? 0) > 0 ? qsTr("; \"As the files say\" takes back what was put right for this album (%n track(s)).", "", page.names.corrected) : ".")
                  + qsTr(" Several artists or genres: put a semicolon between them.")
        }

        // What a catalogue on the internet says the album is.
        Rectangle {
            Layout.fillWidth: true
            Layout.maximumWidth: 860
            visible: page.lookedUp
            implicitHeight: found.implicitHeight + 28
            color: Theme.raised
            border.color: Theme.line
            ColumnLayout {
                id: found
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.top: parent.top
                anchors.margins: 14
                spacing: 8
                RowLayout {
                    Layout.fillWidth: true
                    spacing: 10
                    Label2 {
                        Layout.fillWidth: true
                        wrapMode: Text.Wrap
                        text: lookup.said + (lookup.busy ? " …" : "")
                        color: lookup.failed ? Theme.signal : Theme.paper
                    }
                    TextButton {
                        text: qsTr("Close")
                        onClicked: {
                            page.lookedUp = false
                            page.takePicture = false
                            lookup.clear()
                        }
                    }
                }
                Label2 {
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    text: qsTr("From MusicBrainz, an open catalogue of records on the internet. The title and artist above were sent to ask; nothing about you or your files was. Other words in those two fields, and \"Look it up\" again, ask anew.")
                }
                // The editions found: the one looked at is lit, a click looks at another. The
                // likeliest few are shown; the rest on asking.
                Repeater {
                    model: page.allEditions ? lookup.editions : lookup.editions.slice(0, 5)
                    Rectangle {
                        id: edition
                        required property var modelData
                        Layout.fillWidth: true
                        implicitHeight: 40
                        color: editionArea.containsMouse ? Theme.panel : "transparent"
                        Rectangle { width: 3; height: parent.height; color: edition.modelData.chosen ? Theme.signal : "transparent" }
                        Text {
                            textFormat: Text.PlainText
                            id: editionName
                            x: 12
                            y: 4
                            width: parent.width - 24
                            text: edition.modelData.title + "   ·   " + edition.modelData.artist
                            color: edition.modelData.chosen ? Theme.paper : Theme.dim
                            font.pixelSize: Theme.normal
                            elide: Text.ElideRight
                        }
                        Label2 {
                            x: 12
                            anchors.top: editionName.bottom
                            anchors.topMargin: 1
                            width: parent.width - 24
                            elide: Text.ElideRight
                            text: edition.modelData.line + (edition.modelData.words.length > 0 ? "   ·   " + edition.modelData.words : "")
                        }
                        Press {
                            id: editionArea
                            role: Accessible.RadioButton
                            checkable: true
                            checked: edition.modelData.chosen
                            name: edition.modelData.title + ", " + edition.modelData.artist
                            description: edition.modelData.line + (edition.modelData.words.length > 0 ? ", " + edition.modelData.words : "")
                            onActivated: lookup.choose(edition.modelData.id)
                        }
                    }
                }
                Label2 {
                    visible: lookup.editions.length > 5
                    text: page.allEditions ? qsTr("show only the likeliest") : qsTr("show all %1").arg(lookup.editions.length)
                    caps: true
                    color: moreArea.containsMouse ? Theme.signal : Theme.dim
                    Layout.leftMargin: 12
                    Press { id: moreArea; anchors.margins: -6; ring: 4; onActivated: page.allEditions = !page.allEditions }
                }
                // What to take of the one looked at.
                RowLayout {
                    Layout.fillWidth: true
                    Layout.topMargin: 4
                    spacing: 14
                    visible: (lookup.chosen.tracks ?? []).length > 0
                    Rectangle {
                        Layout.preferredWidth: 96
                        Layout.preferredHeight: 96
                        color: Theme.panel
                        border.color: page.takePicture && page.foundPicture.length > 0 ? Theme.signal : Theme.line
                        Image {
                            anchors.fill: parent
                            anchors.margins: 1
                            visible: page.foundPicture.length > 0
                            source: lookup.chosen.pictureUrl ?? ""
                            sourceSize.width: 192
                            sourceSize.height: 192
                            fillMode: Image.PreserveAspectFit
                            asynchronous: true
                        }
                        Label2 {
                            anchors.centerIn: parent
                            width: parent.width - 12
                            horizontalAlignment: Text.AlignHCenter
                            wrapMode: Text.Wrap
                            visible: page.foundPicture.length === 0
                            text: lookup.pictureComing ? qsTr("fetching the picture") : qsTr("no picture could be fetched")
                            color: Theme.faint
                        }
                    }
                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: 8
                        Label2 {
                            Layout.fillWidth: true
                            wrapMode: Text.Wrap
                            text: qsTr("\"Take these names\" puts what this edition says into the fields below, for you to look at. Nothing is kept before \"Keep\".")
                        }
                        Flow {
                            Layout.fillWidth: true
                            spacing: 8
                            TextButton { text: qsTr("Take these names"); strong: true; onClicked: { page.takeNames(); said(qsTr("taken")) } }
                            TextButton {
                                choice: true
                                text: qsTr("Take the picture")
                                lit: page.takePicture
                                visible: page.foundPicture.length > 0
                                onClicked: page.takePicture = !page.takePicture
                            }
                            RowWord { visible: page.foundPicture.length > 0; text: lookup.chosen.pictureSize ?? "" }
                        }
                    }
                }
            }
        }

        // Into the files themselves: offered where something is kept in Arietta only.
        ColumnLayout {
            Layout.fillWidth: true
            Layout.maximumWidth: 860
            Layout.topMargin: 4
            spacing: 8
            visible: (page.names.corrected ?? 0) > 0 || library.writingNames || page.outcome.length > 0
            RowLayout {
                Layout.fillWidth: true
                spacing: 8
                visible: page.plan === null && !library.writingNames
                TextButton {
                    text: qsTr("Write into the files")
                    enabledNow: (page.names.corrected ?? 0) > 0 && !page.anything && !page.waiting && !page.rereading && !library.scanning
                    onClicked: {
                        page.outcome = ""
                        page.outcomeKept = []
                        library.lookAtNames(page.albumId)
                    }
                }
                Label2 {
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    visible: (page.names.corrected ?? 0) > 0
                    text: page.anything ? qsTr("Keep what you typed first.") : qsTr("Makes what was put right part of the files, so that other programs see it too.")
                }
            }
            // What it will do, said before it does anything.
            Rectangle {
                Layout.fillWidth: true
                visible: page.plan !== null && !library.writingNames
                implicitHeight: asked.implicitHeight + 28
                color: Theme.raised
                border.color: Theme.line
                ColumnLayout {
                    id: asked
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.top: parent.top
                    anchors.margins: 14
                    spacing: 8
                    Text {
                        textFormat: Text.PlainText
                        Layout.fillWidth: true
                        wrapMode: Text.Wrap
                        color: Theme.paper
                        font.pixelSize: Theme.normal
                        text: page.plan === null ? "" : page.plan.files > 0
                              ? qsTr("The names will be written into %n file(s) of this album.", "", page.plan.files)
                              : page.plan.already > 0 ? qsTr("The files say these names already. Nothing needs to be written.") : qsTr("None of these files can be written to.")
                    }
                    Label2 {
                        Layout.fillWidth: true
                        wrapMode: Text.Wrap
                        visible: page.plan !== null && page.plan.files > 0
                        text: qsTr("Each file is written as a copy beside it. The copy takes the file's place only when it has been checked: the names read back right, every other tag and picture is as it was, and the music is the same, sample for sample. Otherwise the file stays as it is and the name stays in Arietta. Once written, Arietta cannot take it back.")
                    }
                    Repeater {
                        model: page.plan !== null ? page.plan.kept : []
                        Label2 {
                            required property var modelData
                            Layout.fillWidth: true
                            wrapMode: Text.Wrap
                            text: qsTr("Not written to, its names stay in Arietta: %1 (%2)").arg(modelData.file).arg(modelData.why)
                        }
                    }
                    Flow {
                        Layout.fillWidth: true
                        spacing: 8
                        TextButton {
                            text: qsTr("Write")
                            strong: true
                            visible: page.plan !== null && page.plan.files > 0
                            onClicked: library.writeNames(page.albumId)
                        }
                        TextButton { text: page.plan !== null && page.plan.files > 0 ? qsTr("Not now") : qsTr("Close"); onClicked: page.plan = null }
                    }
                }
            }
            RowLayout {
                Layout.fillWidth: true
                spacing: 12
                visible: library.writingNames
                Label2 { Layout.fillWidth: true; wrapMode: Text.Wrap; elide: Text.ElideNone; text: library.namesWriteText; color: Theme.signal }
                TextButton { text: qsTr("Stop"); onClicked: library.stopWritingNames() }
            }
            Label2 {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                visible: page.outcome.length > 0 && !library.writingNames
                text: page.outcome
                color: Theme.paper
            }
            Repeater {
                model: library.writingNames ? [] : page.outcomeKept
                Label2 {
                    required property var modelData
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    text: modelData.file + ": " + modelData.why
                }
            }
        }

        Label2 { Layout.topMargin: 10; text: qsTr("The album"); caps: true; color: Theme.signal }
        GridLayout {
            enabled: !page.waiting         // (what was typed after "Keep" would go with the page)
            columns: 4
            columnSpacing: 12
            rowSpacing: 8
            Label2 { text: qsTr("Title") }
            Field { id: album; Layout.columnSpan: 3; Layout.fillWidth: true; Layout.maximumWidth: 720; onTextChanged: page.changes += 1 }
            Label2 { text: qsTr("Artist") }
            Field { id: albumArtist; Layout.columnSpan: 3; Layout.fillWidth: true; Layout.maximumWidth: 720; onTextChanged: page.changes += 1 }
            Label2 { text: qsTr("Year") }
            Field { id: date; Layout.preferredWidth: 140; hint: "1973"; onTextChanged: page.changes += 1 }
            Label2 { text: qsTr("Genre"); Layout.leftMargin: 12 }
            Field { id: genre; Layout.fillWidth: true; Layout.maximumWidth: 480; onTextChanged: page.changes += 1 }
        }

        Label2 { Layout.topMargin: 10; text: qsTr("Its tracks: number, title, artist"); caps: true; color: Theme.signal }
        Repeater {
            model: page.names.tracks ?? []
            RowLayout {
                id: row
                enabled: !page.waiting
                required property var modelData
                Layout.fillWidth: true
                spacing: 8
                Field {
                    Layout.preferredWidth: 56
                    text: page.fills >= 0 ? page.valueOf(row.modelData.trackId, "track", row.modelData.track > 0 ? String(row.modelData.track) : "") : ""
                    onTextChanged: page.type(row.modelData.trackId, "track", text.trim(), row.modelData.track > 0 ? String(row.modelData.track) : "")
                }
                Field {
                    Layout.fillWidth: true
                    Layout.preferredWidth: 3
                    text: page.fills >= 0 ? page.valueOf(row.modelData.trackId, "title", row.modelData.title) : ""
                    onTextChanged: page.type(row.modelData.trackId, "title", text, row.modelData.title)
                }
                Field {
                    Layout.fillWidth: true
                    Layout.preferredWidth: 2
                    text: page.fills >= 0 ? page.valueOf(row.modelData.trackId, "artist", row.modelData.artist) : ""
                    onTextChanged: page.type(row.modelData.trackId, "artist", text, row.modelData.artist)
                }
            }
        }
    }
    }
}
