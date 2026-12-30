// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts

// One album: its picture, what it is, and its tracks.
BrowsePage {
    navigationViews: [credit.focusTarget, tracks]
    id: page
    // The store shares one detail model. Restore it when Back uncovers this page.
    required property var albumKey
    // (Another album opened over it had the one model: where this one was, and what was chosen in it, is put back.)
    property var place: null
    function note() {
        if (album.albumId === albumKey)
            place = { y: tracks.contentY, at: tracks.currentIndex, chosen: tracks.chosenKeys, many: tracks.chosenCount, anchor: tracks.anchor }
    }
    StackView.onDeactivating: note()
    StackView.onActivated: {
        if (album.albumId === albumKey) return
        library.openAlbum(albumKey)
        if (!place || album.albumId !== albumKey) return
        const was = place
        Qt.callLater(() => {
            if (was.at < tracks.count) tracks.currentIndex = was.at
            tracks.setChosen(was.chosen, was.many)
            tracks.anchor = was.anchor
            tracks.prune()
            tracks.forceLayout()
            tracks.contentY = Math.max(tracks.originY, Math.min(was.y, tracks.originY + tracks.contentHeight - tracks.height))
        })
    }
    // Names put right can make it another album of the library, with a number of its own, once the
    // files have been read again: the page goes with its first track. (It stood there empty.)
    property var firstTrack: 0
    function follow() {
        if (StackView.status !== StackView.Active) return
        const shown = library.album.albumId ?? 0
        if (shown === albumKey) firstTrack = library.albumTracks.count > 0 ? library.albumTracks.value(0, "trackId") : 0
        else if (shown === 0 && firstTrack > 0) {
            const now = library.albumOfTrack(firstTrack)
            if (now === albumKey || !(now > 0)) return
            albumKey = now
            library.openAlbum(now)
        }
    }
    StackView.onStatusChanged: follow()
    Connections { target: library; function onAlbumChanged() { page.follow() } }
    readonly property var album: library.album
    readonly property string heading: ""
    readonly property string pageName: album.title ?? ""   // (the title stands on the page itself, not in the head)
    readonly property string ownPicture: album.albumId === albumKey ? album.cover ?? "" : library.coverOfAlbum(albumKey)     // (the window is in its colour)
    property bool otherForm: false     // the multichannel form of a disc that has two
    // The picture as large as the page allows, within reason.
    readonly property int side: Math.round(Math.max(308, Math.min(420, (page.width - 2 * Theme.edge) * 0.3)))
    readonly property bool shortPage: height < 550
    // What is done with an album less often: under "More…", a menu as an album tile's.
    function offerMore(over) {
        const id = page.album.albumId
        more.offer([{ text: qsTr("Add to a playlist…"), act: () => ApplicationWindow.window.choosePlaylist(page.otherForm ? library.otherFormOfAlbum(id) : [], id, false) },
                    // Wrong or missing names are put right in the library; the files are left as they are.
                    { text: qsTr("Edit tags"), act: () => ApplicationWindow.window.openNames(id) },
                    // Copies in another kind of file (for a phone, a car, a player without DSD); the music stays as it is.
                    { text: qsTr("Write as other files"), act: () => ApplicationWindow.window.openConvert({ albumId: id, otherForm: page.otherForm }) },
                    { text: qsTr("Show the folder"), act: () => library.showFolder(id) }].concat((playback.setting("tools", []) || []).map(t => ({ text: qsTr("Open in %1").arg(t.name), act: () => library.runTool(t, 0, id) }))), over)
    }
    RowMenu { id: more; ofButton: true }

    RowLayout {
        anchors.fill: parent
        anchors.margins: Theme.edge
        anchors.topMargin: page.shortPage ? 14 : Theme.edge
        anchors.bottomMargin: anchors.topMargin
        spacing: 14                        // (and the room of the scroll bar beside the column)

        // The column scrolls where it is higher than the page (booklets, a note, longer words in a small window): its
        // last button lay half under the player's bar.
        Flickable {
            id: column
            Layout.fillHeight: true
            Layout.preferredWidth: page.side + 14
            Layout.maximumWidth: page.side + 14
            contentHeight: about.implicitHeight
            clip: contentHeight > height     // (or the ring of the keys is cut at its left)
            boundsBehavior: Flickable.StopAtBounds
            ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

            ColumnLayout {
                id: about
                width: page.side
                spacing: page.shortPage ? 5 : 10
                Cover {
                    // As large as leaves what stands under it in view.
                    readonly property int size: Math.max(80, Math.min(page.side, column.height - about.spacing - below.implicitHeight))
                    Layout.preferredWidth: size
                    Layout.preferredHeight: size
                    source: page.album.cover ?? ""
                    name: page.album.title ?? ""
                    taken: findCover.visible ? findWords.height + 8 : 0
                    Press {
                        id: findCover
                        visible: parent.source.length === 0 && page.album.albumId > 0
                        name: qsTr("Find cover online")
                        tip: qsTr("Search MusicBrainz using the album title and artist")
                        description: tip
                        onActivated: ApplicationWindow.window.openNames(page.album.albumId, false, true)
                        Label2 {
                            id: findWords
                            anchors.bottom: parent.bottom
                            anchors.bottomMargin: 8
                            width: parent.width
                            horizontalAlignment: Text.AlignHCenter
                            wrapMode: Text.Wrap
                            elide: Text.ElideNone
                            text: findCover.name
                            color: findCover.containsMouse || findCover.activeFocus ? Theme.signal : Theme.paper
                            font.underline: findCover.containsMouse
                        }
                    }
                }
                ColumnLayout {
                    id: below
                    Layout.fillWidth: true
                    spacing: about.spacing
                    Text {
                        textFormat: Text.PlainText
                        Layout.fillWidth: true
                        Layout.topMargin: 8
                        text: page.album.title ?? ""
                        color: Theme.paper
                        font.pixelSize: page.shortPage ? Theme.large : text.length > 40 ? Theme.large : 28
                        font.weight: Font.Bold
                        lineHeight: 1.05
                        wrapMode: Text.Wrap
                        maximumLineCount: page.shortPage ? 2 : 3
                        elide: Text.ElideRight
                    }
                    ArtistLink {
                        id: credit
                        Layout.fillWidth: true
                        text: page.album.artist ?? ""
                        ink: Theme.paper
                        font.pixelSize: page.shortPage ? Theme.normal + 1 : Theme.normal + 3
                        elide: Text.ElideRight
                    }
                    Flow {
                        Layout.fillWidth: true
                        spacing: 10
                        Repeater {
                            model: (page.album.year > 0 ? [{ kind: "year", word: String(page.album.year) }] : [])
                                .concat((page.album.genres ?? []).map(g => ({ kind: "genre", word: g })))
                            Label2 {
                                required property var modelData
                                text: modelData.word
                                width: Math.min(implicitWidth, parent.width)
                                elide: Text.ElideRight
                                font.underline: follow.containsMouse
                                color: follow.containsMouse ? Theme.signal : Theme.paper
                                Press {
                                    id: follow
                                    role: Accessible.Link
                                    name: modelData.kind === "year" ? qsTr("Year: %1").arg(modelData.word) : qsTr("Genre: %1").arg(modelData.word)
                                    onActivated: ApplicationWindow.window.related(modelData.kind, modelData.word)
                                }
                            }
                        }
                        Label2 {
                            width: Math.min(implicitWidth, parent.width)
                            wrapMode: Text.Wrap
                            text: {
                                const a = page.album
                                if (!a.albumId) return ""
                                const parts = []
                                parts.push(qsTr("%n track(s)", "", a.tracks))
                                if (a.discs > 1) parts.push(qsTr("%n disc(s)", "", a.discs))
                                parts.push(a.duration)
                                return parts.join("  ·  ")
                            }
                        }
                    }
                    Label2 {
                        Layout.fillWidth: true
                        text: (page.album.format ?? "") + (page.album.otherForm ? "  ·  " + qsTr("stereo and %1 channels").arg(page.album.channels) : "")
                        color: Theme.paper
                    }
                    Flow {
                        Layout.fillWidth: true
                        Layout.topMargin: page.shortPage ? 4 : 10
                        spacing: 8
                        TextButton { text: qsTr("Play"); strong: true; onClicked: playback.playAlbum(page.album.albumId, 0, page.otherForm) }
                        TextButton { text: qsTr("Next"); onClicked: { playback.queueAlbum(page.album.albumId, true, page.otherForm); said(qsTr("is next")) } }
                        TextButton { text: qsTr("Queue"); onClicked: { playback.queueAlbum(page.album.albumId, false, page.otherForm); said(qsTr("added")) } }
                        TextButton {
                            id: moreButton
                            text: qsTr("More…")
                            name: qsTr("More for this album")
                            onClicked: page.offerMore(moreButton)
                        }
                    }
                    TextButton {
                        choice: true
                        visible: page.album.otherForm === true
                        text: page.otherForm ? qsTr("%1 channels").arg(page.album.channels) : qsTr("Stereo")
                        lit: page.otherForm
                        onClicked: page.otherForm = !page.otherForm
                    }
                    // Its booklets (documents beside the music), opened in the system's program only when pressed.
                    Flow {
                        Layout.fillWidth: true
                        visible: (page.album.booklets ?? []).length > 0
                        spacing: 8
                        Repeater {
                            model: page.album.booklets ?? []
                            TextButton {
                                required property var modelData
                                text: (page.album.booklets ?? []).length === 1 ? qsTr("Booklet") : modelData.name
                                name: qsTr("Open the booklet %1").arg(modelData.name)
                                onClicked: library.openBooklet(modelData.path)
                            }
                        }
                    }
                    // The listener's own words on the album, kept in the library.
                    Text {
                        id: noteWords
                        objectName: "albumNote"
                        textFormat: Text.PlainText
                        Layout.fillWidth: true
                        Layout.topMargin: 6
                        visible: text.length > 0
                        text: page.album.note ?? ""
                        color: Theme.paper
                        font.pixelSize: Theme.normal
                        font.italic: true
                        wrapMode: Text.Wrap
                        maximumLineCount: page.shortPage ? 2 : 4
                        elide: Text.ElideRight
                        Accessible.role: Accessible.StaticText
                        Accessible.name: qsTr("Your note: %1").arg(text)
                    }
                    TextButton {
                        text: (page.album.note ?? "").length > 0 ? qsTr("Change the note") : qsTr("Write a note")
                        name: (page.album.note ?? "").length > 0 ? qsTr("Change your note on this album") : qsTr("Write a note on this album")
                        onClicked: ApplicationWindow.window.editNote("album", page.album.albumId, page.album.title ?? "")
                    }
                }
            }
        }
        TrackList {
            id: tracks
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.rightMargin: -12          // (its rows have that much of their own)
            model: library.albumTracks
            albumArtist: page.album.artist ?? ""
            withFormat: page.album.formats === true
            withPlays: true
            onPlayed: row => playback.playAlbum(page.album.albumId, row, page.otherForm)
            // (The list is the stereo one; what is heard, queued or kept is the form chosen.)
            heardFor: trackIds => page.otherForm ? library.otherForms(trackIds) : trackIds
            onQueued: (trackId, next) => playback.queueTrack(heardFor([trackId])[0], next)
            onListed: trackId => ApplicationWindow.window.choosePlaylist(heardFor([trackId]), 0, false)
        }
    }
}
