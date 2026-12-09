// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts

// The window: a rail to choose what to look at, the page, and what plays along the bottom.
ApplicationWindow {
    id: window
    width: startWidth
    height: startHeight
    minimumWidth: 900
    minimumHeight: 560
    // Shown by main.cpp once it is placed where it was left (window_place.h).
    visible: false
    title: playback.playing ? playback.title + qsTr(" · Arietta") : "Arietta"
    color: Theme.night

    property string place: "albums"    // which of the rail's pages is shown underneath
    // Where the keys go when they are taken off a control (Escape, a click beside a field):
    // nothing that takes keys, so that the window's own keys (the space bar) have them. Given to
    // the window's root item instead, they stay where they were in Qt 6.8, which counts that item
    // as having them already.
    Item { id: keysAway; objectName: "keysAway" }

    // The keys on something a page does not show (below or above what is in view, or under the
    // bar along the bottom): the page scrolls until it is shown. Tab went on to a field out of
    // view, and nothing showed where the typing went. A list keeps its own row in view, so for
    // something in a list it is the list that is shown; something large that is partly in view
    // is left where it is, so that a click into a long text does not move it.
    onActiveFocusItemChanged: showFocused(activeFocusItem)
    function showFocused(item) {
        if (!item || !item.visible) return
        let shown = item
        for (let p = item.parent; p; p = p.parent) {
            if (p instanceof ListView || p instanceof GridView) { shown = p; continue }
            if (!(p instanceof Flickable)) continue
            const top = shown.mapToItem(p.contentItem, 0, 0).y, bottom = top + shown.height
            const from = p.contentY, to = p.contentY + p.height
            if (top >= from && bottom <= to) return
            const room = 16
            if (shown.height > p.height - 2 * room && bottom > from && top < to) return
            let want = bottom + room > to ? bottom + room - p.height : from
            if (top - room < want) want = top - room
            const lowest = p.originY + Math.max(0, p.contentHeight - p.height)
            p.contentY = Math.min(lowest, Math.max(p.originY, want))
            return
        }
    }
    function keysOff() { keysAway.forceActiveFocus() }
    // Whether the keys are on something Tab reaches (or inside it: the row of a list).
    function keysOnAControl() {
        for (let item = window.activeFocusItem; item && item !== window.contentItem; item = item.parent)
            if (item.activeFocusOnTab === true) return true
        return false
    }
    // The heading of the page shown (for the tests of the window, and for a screen reader's title).
    readonly property string heading: !stack.currentItem ? "" : stack.currentItem.pageName !== undefined ? stack.currentItem.pageName : stack.currentItem.heading

    // Only the page, on the whole screen: no rail, no bar (for the pictures drawn to the music).
    property bool bare: false
    property int visibilityBefore: Window.Windowed
    function fullScreen(on) {
        if (on === bare) return
        if (on) {
            visibilityBefore = visibility
            bare = true
            showFullScreen()
        } else {
            bare = false
            if (visibilityBefore === Window.Maximized) showMaximized()
            else showNormal()
        }
    }

    // Before a page is left: if it holds changes that are not kept (`unkept`), the listener
    // says what is to become of them, and only then is it left (or not).
    function leaving(then) {
        const page = stack.currentItem
        if (page && page.unkept === true) unkeptQuestion.ask(page, then)
        else then()
    }
    // The pages of the library's lists are made once and kept: back on one of them, it is as it
    // was left (where it was scrolled to, what it was narrowed to, its order). The others are made
    // anew each time.
    property var keptPages: ({})
    function keptPage(name) {
        const made = { albums: albumsPage, tracks: tracksPage, artists: artistsPage }
        if (!made[name]) return null
        if (!keptPages[name]) keptPages[name] = made[name].createObject(pageKeeper)
        return keptPages[name]
    }
    function show(name) {
        leaving(() => {
            place = name
            searchField.text = ""
            const kept = keptPage(name)
            if (kept && stack.depth > 0 && stack.get(0) === kept) {
                stack.pop(null, StackView.Immediate)
                return
            }
            const pages = { now: nowPage, disc: discPage, playlists: playlistsPage, server: serverPage, radio: radioPage, folders: foldersPage, queue: queuePage, listening: listeningPage, settings: settingsPage }
            stack.replace(null, kept ?? pages[name] ?? keptPage("albums"), StackView.Immediate)
        })
    }
    function openPlaylist(playlistId) {
        library.openPlaylist(playlistId)
        stack.push(playlistPage, {}, StackView.Immediate)
    }
    // Asks which playlist some tracks, an album or the queue should go into (any page may ask).
    function choosePlaylist(tracks, album, fromQueue) { playlistChooser.ask(tracks, album, fromQueue) }
    function openAlbum(albumId) {
        leaving(() => {
            library.openAlbum(albumId)
            stack.push(albumPage, {}, StackView.Immediate)
        })
    }
    // The settings at one of their parts ("general", "library", "output", "sound").
    function showSettings(part) {
        playback.setSetting("settingsTab", part)
        show("settings")
    }
    function openEq() { stack.push(eqPage, {}, StackView.Immediate) }
    function openReport() { stack.push(reportPage, {}, StackView.Immediate) }
    // What an album and its tracks are called, to be put right.
    // An album's or a playlist's tracks written as files of another kind: what = {albumId, otherForm} or {playlistId}.
    function openConvert(what) { stack.push(convertPage, { what: what }, StackView.Immediate) }
    function openRip() { stack.push(ripPage, {}, StackView.Immediate) }
    function openNames(albumId, asked, lookedUp) { stack.push(namesPage, { albumId: albumId, askAtOnce: asked === true, lookUpAtOnce: lookedUp === true }, StackView.Immediate) }
    // The rule of a playlist that keeps itself: of a new one (no id), or of one that is there.
    function openRule(playlistId, name, rule) { stack.push(rulePage, { playlistId: playlistId, playlistName: name, startRule: rule }, StackView.Immediate) }
    function openArtist(personId) {
        library.showArtist(personId)
        stack.push(artistPage, {}, StackView.Immediate)
    }
    function openComposer(personId) {
        library.showComposer(personId)
        stack.push(composerPage, {}, StackView.Immediate)
    }

    Component.onCompleted: {
        Theme.more = playback.setting("contrast", false) === true
        stack.push(keptPage("albums"), {}, StackView.Immediate)
        // A page named when the app was started (for looking at it without a screen).
        const page = startPage
        if (page === "now" || page === "disc" || page === "tracks" || page === "artists" || page === "playlists" || page === "server" || page === "radio" || page === "folders" || page === "queue" || page === "listening" || page === "settings") show(page)
        else if (page === "radio:find" || page.startsWith("radio:find:")) {
            // The directory of stations, with these words looked for ("radio:find:jazz").
            show("radio")
            stack.currentItem.find(page.slice(11))
        }
        else if (page.startsWith("server:")) {
            // The music on the first server kept: "server:artists", "server:album:ID", "server:search:WORDS".
            show("server")
            if (page === "server:artists") servers.showArtists()
            else if (page.startsWith("server:album:")) servers.openAlbum(page.slice(13))
            else if (page.startsWith("server:search:")) servers.search(page.slice(14))
        }
        else if (page.startsWith("folder:")) {
            library.openFolder(page.slice(7))
            show("folders")
        }
        else if (page === "lyrics") {
            // "Now playing" with the song's words chosen, whatever was chosen last.
            place = "now"
            stack.replace(null, nowPage, { wordsChosen: true }, StackView.Immediate)
        }
        else if (page.startsWith("playlist:")) openPlaylist(parseInt(page.slice(9)))
        else if (page === "eq" || page === "eq:changed") {
            showSettings("sound")
            openEq()
            // (For a picture of the page as it is with a change that is not kept.)
            if (page === "eq:changed" && playback.eqBands.count > 0)
                playback.setEqBand(0, playback.eqBands.value(0, "kind"), playback.eqBands.value(0, "hz"), playback.eqBands.value(0, "gain") + 2.5, playback.eqBands.value(0, "q"))
        }
        else if (page === "report") {
            showSettings("output")
            openReport()
        }
        else if (page === "choose") choosePlaylist([], 0, false)
        else if (page === "rule" || page.startsWith("rule:")) {
            show("playlists")
            openRule(0, "", page.slice(5))
        }
        else if (page.startsWith("album:")) openAlbum(parseInt(page.slice(6)))
        else if (page === "settings:ratings") {
            // The settings with the library's ratings looked at for writing into the files.
            showSettings("library")
            library.planRatings()
        }
        else if (["settings:general", "settings:library", "settings:output", "settings:sound"].indexOf(page) >= 0) showSettings(page.slice(9))
        else if (page.startsWith("names:")) {
            // "names:12", or "names:12:write" with the question about writing into the files asked.
            openAlbum(parseInt(page.slice(6)))
            openNames(parseInt(page.slice(6)), page.endsWith(":write"), page.endsWith(":lookup"))
        }
        else if (page.startsWith("convert:album:")) {
            openAlbum(parseInt(page.slice(14)))
            openConvert({ albumId: parseInt(page.slice(14)) })
        }
        else if (page.startsWith("convert:playlist:")) openConvert({ playlistId: parseInt(page.slice(17)) })
        else if (page === "rip") {
            show("disc")
            openRip()
        }
        else if (page.startsWith("artist:")) openArtist(parseInt(page.slice(7)))
        else if (page === "composers") {
            keptPage("artists").showComposers(true)
            show("artists")
        }
        else if (page.startsWith("composer:")) openComposer(parseInt(page.slice(9)))
        else if (page.startsWith("search:")) searchField.text = page.slice(7)
    }

    // Closing the window ends Arietta, unless the listener has it play on (Settings, "On the desktop").
    onClosing: close => {
        if (desktop.keepRunning) {
            close.accepted = false
            window.hide()
        } else {
            Qt.quit()
        }
    }
    Shortcut { sequences: [StandardKey.Quit, "Ctrl+Q"]; onActivated: Qt.quit() }   // (Windows has no standard key for it)

    // Music dropped on the window (from a file manager): files, folders, playlists. It goes to
    // the end of the queue, so that a drop never interrupts what plays; into an empty queue it
    // plays at once.
    DropArea {
        anchors.fill: parent
        keys: ["text/uri-list"]
        onDropped: drop => {
            if (!drop.hasUrls) return
            // On a playlist's page they are meant for the playlist.
            const page = stack.currentItem
            if (page && page.takesDrops === true) page.dropped(drop.urls)
            else playback.open(drop.urls, playback.queue.count === 0 ? 0 : 1)
            drop.accept(Qt.CopyAction)
        }
    }

    // A click anywhere but into the line being typed into ends the typing, and the keys are the
    // player's again. Without it the search kept them after a click on an album or a button, and
    // the space bar typed into the search instead of pausing ("sometimes it does, sometimes not").
    // A handler of an item above everything, which only looks: the click goes on to what is under it.
    Item {
        anchors.fill: parent
        z: 10000
        PointHandler {
            acceptedButtons: Qt.LeftButton | Qt.RightButton | Qt.MiddleButton
            onActiveChanged: {
                if (!active) return
                const typing = window.activeFocusItem
                if (!typing || !(typing instanceof TextInput || typing instanceof TextEdit)) return
                const at = typing.mapFromItem(null, point.scenePosition.x, point.scenePosition.y)
                if (!typing.contains(Qt.point(at.x, at.y))) window.keysOff()
            }
        }
    }

    // Not while something is being typed, where a space is a space.
    Shortcut {
        sequence: "Space"
        enabled: !(window.activeFocusItem instanceof TextInput || window.activeFocusItem instanceof TextEdit)
        onActivated: playback.togglePause()
    }
    Shortcut { sequence: "Ctrl+Right"; onActivated: playback.next() }
    Shortcut { sequence: "Ctrl+Left"; onActivated: playback.previous() }
    Shortcut { sequences: ["Ctrl+F", "/"]; onActivated: searchField.forceActiveFocus() }
    // The volume in steps of 3 dB over the slider's range (down to -60 dB, below that silent),
    // and jumps of ten seconds (not in a station). A field being typed in keeps Shift+arrows
    // for itself (it claims them before shortcuts are looked at).
    // As other players have them (Ctrl+S, Ctrl+R and Ctrl+Shift+Down as in Spotify's). Ratings
    // with Ctrl and a figure, not Ctrl+Alt: AltGr comes as Ctrl+Alt on Windows, and with a
    // figure it types brackets on German keyboards.
    Shortcut { sequence: "Ctrl+S"; onActivated: playback.cycleShuffle(true) }
    Shortcut { sequence: "Ctrl+R"; onActivated: playback.cycleRepeat(true) }
    Shortcut { sequence: "Ctrl+Shift+Down"; onActivated: playback.toggleMute() }
    // Slower, faster, and as recorded and back (VLC's and mpv's keys; a text field takes them as letters first).
    Shortcut { sequence: "["; enabled: playback.speedPossible; onActivated: playback.stepSpeed(-1, true) }
    Shortcut { sequence: "]"; enabled: playback.speedPossible; onActivated: playback.stepSpeed(1, true) }
    Shortcut { sequence: "="; enabled: playback.speedPossible; onActivated: playback.toggleSpeed(true) }
    Shortcut { sequence: "Ctrl+0"; onActivated: playback.rateWhatPlays(0) }
    Shortcut { sequence: "Ctrl+1"; onActivated: playback.rateWhatPlays(1) }
    Shortcut { sequence: "Ctrl+2"; onActivated: playback.rateWhatPlays(2) }
    Shortcut { sequence: "Ctrl+3"; onActivated: playback.rateWhatPlays(3) }
    Shortcut { sequence: "Ctrl+4"; onActivated: playback.rateWhatPlays(4) }
    Shortcut { sequence: "Ctrl+5"; onActivated: playback.rateWhatPlays(5) }
    Shortcut { sequence: "Ctrl+Up"; onActivated: playback.stepVolume(1) }
    Shortcut { sequence: "Ctrl+Down"; onActivated: playback.stepVolume(-1) }
    Shortcut { sequence: "Shift+Right"; enabled: playback.playing && !playback.live; onActivated: playback.seek(Math.min(playback.duration, playback.position + 10)) }
    Shortcut { sequence: "Shift+Left"; enabled: playback.playing && !playback.live; onActivated: playback.seek(Math.max(0, playback.position - 10)) }
    // Escape: out of the whole screen; the search emptied; the keys taken off the control they are
    // on (so that the space bar plays and pauses again); back from a page.
    Shortcut {
        sequence: "Escape"
        onActivated: {
            if (window.bare) window.fullScreen(false)
            else if (searchField.text.length > 0) searchField.text = ""
            else if (window.keysOnAControl()) window.keysOff()
            else if (stack.depth > 1) window.leaving(() => stack.pop(StackView.Immediate))
            searchField.focus = false
        }
    }
    Shortcut { sequence: "Alt+Left"; enabled: stack.depth > 1; onActivated: window.leaving(() => stack.pop(StackView.Immediate)) }

    RowLayout {
        anchors.fill: parent
        anchors.bottomMargin: window.bare ? 0 : nowBar.height
        spacing: 0

        // The rail.
        Rectangle {
            visible: !window.bare
            Layout.preferredWidth: 200
            Layout.fillHeight: true
            color: Theme.panel
            ColumnLayout {
                anchors.fill: parent
                anchors.margins: 20
                spacing: 4
                Image {
                    source: "qrc:/arietta/branding/logo/arietta-logotype-on-dark.svg"
                    sourceSize.width: 150
                    Layout.bottomMargin: 26
                    Layout.topMargin: 4
                }
                Repeater {
                    // A CD in the drive (or one being read, or a drive that may not be opened) has a page of its own.
                    model: [{ name: "now", word: qsTr("Now playing") }].concat(discs.present || discs.state !== "" ? [{ name: "disc", word: qsTr("CD") }] : []).concat([{ name: "albums", word: qsTr("Albums") }, { name: "tracks", word: qsTr("Tracks") }, { name: "artists", word: qsTr("Artists") }, { name: "playlists", word: qsTr("Playlists") }].concat(servers.kept.count > 0 ? [{ name: "server", word: qsTr("Server") }] : []).concat([
                            { name: "radio", word: qsTr("Radio") }, { name: "folders", word: qsTr("Folders") }, { name: "queue", word: qsTr("Queue") }, { name: "listening", word: qsTr("Listening") }]))
                    Text {
                        textFormat: Text.PlainText
                        Accessible.ignored: true
                        required property var modelData
                        readonly property bool here: window.place === modelData.name && searchField.text.length === 0
                        Layout.fillWidth: true
                        topPadding: 9
                        bottomPadding: 9
                        text: modelData.word
                        color: here ? Theme.signal : railArea.containsMouse ? Theme.paper : Theme.dim
                        font.family: Theme.face
                        font.pixelSize: 17
                        Press { id: railArea; role: Accessible.PageTab; checkable: true; checked: parent.here; ring: -2; onActivated: window.show(modelData.name) }
                    }
                }
                Item { Layout.fillHeight: true }
                Label2 {
                    Layout.fillWidth: true
                    visible: library.scanning
                    text: library.scanText
                    color: Theme.signal
                    wrapMode: Text.Wrap
                }
                // Music handed over from outside is being read (a large folder takes a moment).
                Label2 {
                    Layout.fillWidth: true
                    visible: playback.opening
                    text: qsTr("Reading what was handed over")
                    color: Theme.signal
                    wrapMode: Text.Wrap
                }
                Label2 {
                    Layout.fillWidth: true
                    text: library.summary.split(" · ").join("\n")
                    lineHeight: 1.3
                    wrapMode: Text.Wrap
                    color: Theme.faint
                }
                Text {
                    textFormat: Text.PlainText
                    Accessible.ignored: true
                    Layout.fillWidth: true
                    topPadding: 12
                    text: qsTr("Settings")
                    color: window.place === "settings" ? Theme.signal : settingsArea.containsMouse ? Theme.paper : Theme.dim
                    font.family: Theme.face
                    font.pixelSize: 15
                    Press { id: settingsArea; role: Accessible.PageTab; checkable: true; checked: window.place === "settings"; ring: -2; onActivated: window.show("settings") }
                }
            }
        }

        // The page, under a line with where one is and the search.
        ColumnLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            spacing: 0
            RowLayout {
                visible: !window.bare
                Layout.fillWidth: true
                Layout.preferredHeight: 60
                Layout.leftMargin: 20
                Layout.rightMargin: 20
                spacing: 14
                Label2 {
                    Accessible.ignored: true
                    visible: stack.depth > 1
                    text: qsTr("← back")
                    caps: true
                    color: backArea.containsMouse ? Theme.signal : Theme.dim
                    Press { id: backArea; anchors.margins: -8; name: qsTr("Back"); onActivated: window.leaving(() => stack.pop(StackView.Immediate)) }
                }
                Text {
                    textFormat: Text.PlainText
                    Layout.fillWidth: true
                    text: stack.currentItem ? stack.currentItem.heading : ""
                    color: Theme.paper
                    font.family: Theme.face
                    font.pixelSize: Theme.large
                    font.weight: Font.Light
                    elide: Text.ElideRight
                }
                Rectangle {
                    Layout.preferredWidth: 280
                    Layout.preferredHeight: 34
                    color: Theme.panel
                    border.color: searchField.activeFocus ? Theme.signal : Theme.line
                    HoverHandler { cursorShape: Qt.IBeamCursor }
                    TapHandler { onTapped: searchField.forceActiveFocus() }
                    TextInput {
                        id: searchField
                        activeFocusOnTab: true
                        Accessible.name: qsTr("Search")
                        selectByMouse: true
                        anchors.fill: parent
                        anchors.leftMargin: 12
                        anchors.rightMargin: 12
                        verticalAlignment: TextInput.AlignVCenter
                        color: Theme.paper
                        selectionColor: Theme.signal
                        selectedTextColor: Theme.night
                        font.pixelSize: Theme.normal
                        clip: true
                        Keys.onPressed: event => searchEdit.keys(event)
                        EditMenu { id: searchEdit }
                        // The search goes on as one types; with nothing typed, the page from before is back.
                        onTextChanged: {
                            if (text.trim().length > 0) {
                                library.search(text)
                                if (!(stack.currentItem && stack.currentItem.isSearch === true)) window.leaving(() => stack.push(searchPage, {}, StackView.Immediate))
                            } else if (stack.currentItem && stack.currentItem.isSearch === true) {
                                stack.pop(StackView.Immediate)
                            }
                        }
                        Label2 {
                            Accessible.ignored: true
                            anchors.verticalCenter: parent.verticalCenter
                            visible: searchField.text.length === 0
                            text: qsTr("Search")
                            font.pixelSize: Theme.normal
                            color: Theme.faint
                        }
                    }
                }
            }
            Rectangle { visible: !window.bare; Layout.fillWidth: true; Layout.preferredHeight: 1; color: Theme.line }
            StackView {
                id: stack
                Layout.fillWidth: true
                Layout.fillHeight: true
                clip: true
            }
            // Something the player had to say (a file that could not be played, a conversion), or the library.
            Rectangle {
                Layout.fillWidth: true
                Layout.preferredHeight: visible ? notice.implicitHeight + 20 : 0
                visible: notice.text.length > 0
                color: Theme.raised
                Label2 {
                    id: notice
                    anchors.left: parent.left
                    anchors.right: dismiss.left
                    anchors.margins: 16
                    anchors.verticalCenter: parent.verticalCenter
                    // Said to a screen reader as it comes, whatever the keys are on.
                    onTextChanged: if (text.length > 0) Accessible.announce(text)
                    text: playback.message.length > 0 ? playback.message : library.notice
                    color: Theme.paper
                    wrapMode: Text.Wrap
                    font.pixelSize: Theme.small + 1
                }
                Label2 {
                    Accessible.ignored: true
                    id: dismiss
                    anchors.right: parent.right
                    anchors.rightMargin: 16
                    anchors.verticalCenter: parent.verticalCenter
                    text: qsTr("ok")
                    caps: true
                    color: Theme.signal
                }
                // A click anywhere on it takes it away (the word at its end is small on a wide window).
                Press {
                    name: qsTr("Dismiss")
                    description: notice.text
                    hoverEnabled: false
                    onActivated: playback.message.length > 0 ? playback.dismissMessage() : library.dismissNotice()
                }
            }
        }
    }

    NowBar {
        id: nowBar
        visible: !window.bare
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        onAlbumAsked: albumId => window.openAlbum(albumId)
        onQueueAsked: window.show("queue")
        onNowAsked: window.show("now")
    }

    Component { id: albumsPage; AlbumsPage { onAlbumOpened: albumId => window.openAlbum(albumId); onSettingsAsked: window.showSettings("library") } }
    Component { id: tracksPage; TracksPage { onAlbumOpened: albumId => window.openAlbum(albumId) } }
    // Where the kept pages are while another is shown.
    Item { id: pageKeeper; visible: false }
    Component { id: albumPage; AlbumPage {} }
    Component { id: artistsPage; ArtistsPage { onArtistOpened: personId => window.openArtist(personId); onComposerOpened: personId => window.openComposer(personId) } }
    Component { id: composerPage; ComposerPage { onAlbumOpened: albumId => window.openAlbum(albumId) } }
    Component { id: artistPage; ArtistPage { onAlbumOpened: albumId => window.openAlbum(albumId) } }
    Component { id: searchPage; SearchPage { onAlbumOpened: albumId => window.openAlbum(albumId); onArtistOpened: personId => window.openArtist(personId) } }
    Component { id: radioPage; RadioPage {} }
    Component { id: serverPage; ServerPage {} }
    Component { id: playlistsPage; PlaylistsPage { onPlaylistOpened: playlistId => window.openPlaylist(playlistId); onRuleAsked: window.openRule(0, "", "") } }
    Component {
        id: playlistPage
        PlaylistPage {
            onRemoved: stack.pop(StackView.Immediate)
            onRuleAsked: (playlistId, name, rule) => window.openRule(playlistId, name, rule)
        }
    }
    Component {
        id: rulePage
        RulePage {
            id: ruleEditor
            // Kept: a new one is shown in place of this page; one that was there is what lies underneath.
            onKept: playlistId => {
                const fresh = !ruleEditor.playlistId
                stack.pop(StackView.Immediate)
                if (fresh) window.openPlaylist(playlistId)
            }
        }
    }
    Component { id: foldersPage; FoldersPage {} }
    Component { id: listeningPage; ListeningPage { onAlbumOpened: albumId => window.openAlbum(albumId); onArtistOpened: personId => window.openArtist(personId) } }
    Component { id: queuePage; QueuePage {} }
    Component { id: eqPage; EqPage {} }
    Component { id: reportPage; ReportPage {} }
    Component {
        id: namesPage
        NamesPage {
            // Kept: back to the album, which may be another one now that its name is another.
            onKept: albumId => {
                stack.pop(StackView.Immediate)
                library.openAlbum(albumId)
            }
        }
    }
    Component { id: convertPage; ConvertPage {} }
    Component { id: ripPage; RipPage {} }
    Component { id: nowPage; NowPage { onAlbumOpened: albumId => window.openAlbum(albumId) } }
    Component { id: discPage; DiscPage {} }
    PlaylistChooser { id: playlistChooser }
    // What is to become of changes that are not kept, asked when their page is about to be left.
    Popup {
        id: unkeptQuestion
        property var page: null
        property var then: null
        function ask(aPage, andThen) {
            page = aPage
            then = andThen
            open()
        }
        function answer(keep) {
            if (page) keep ? page.keep() : page.asItWas()
            const go = then
            then = null
            close()
            if (go) go()
        }
        modal: true
        focus: true
        anchors.centerIn: Overlay.overlay
        width: 440
        padding: 18
        closePolicy: Popup.CloseOnEscape
        background: Rectangle { color: Theme.panel; border.color: Theme.line }
        Overlay.modal: Rectangle { color: "#99000000" }
        contentItem: Column {
            spacing: 14
            Label2 { text: qsTr("Not kept yet"); caps: true; color: Theme.signal }
            Text {
                textFormat: Text.PlainText
                width: parent.width
                wrapMode: Text.Wrap
                text: (unkeptQuestion.page ? unkeptQuestion.page.unkeptWhat + " " : "") + qsTr("Keep the changes, or have it as it was?")
                color: Theme.paper
                font.pixelSize: Theme.normal
            }
            Row {
                spacing: 8
                TextButton { text: qsTr("Keep"); strong: true; onClicked: unkeptQuestion.answer(true) }
                TextButton { text: qsTr("As it was"); onClicked: unkeptQuestion.answer(false) }
                TextButton { text: qsTr("Stay here"); onClicked: unkeptQuestion.close() }
            }
        }
    }
    Component { id: settingsPage; SettingsPage {} }
}
