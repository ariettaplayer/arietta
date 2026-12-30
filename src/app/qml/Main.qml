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

    // The ground: "system" follows the system's dark or light (Qt.styleHints.colorScheme, which
    // changes while Arietta runs), "dark" and "light" are one of them always.
    property string themeChosen: playback.setting("theme", "system")
    function chooseTheme(which) {
        playback.setSetting("theme", which)
        themeChosen = which
    }
    Binding {
        target: Theme
        property: "light"
        value: window.themeChosen === "light" || (window.themeChosen === "system" && Qt.styleHints.colorScheme === Qt.ColorScheme.Light)
    }
    // The title bar and the window's edge in the same colours, where the system lets a program
    // say them (frame_colours.h): the bar is the night (or paper's ground), its words paper.
    function dressFrames() {
        desktop.setFrameColours(Theme.plainNight, Theme.paper, Theme.plainDim, Theme.plainLine, Theme.light, window.themeChosen === "system")
    }
    onThemeChosenChanged: dressFrames()
    Connections {
        target: Theme
        function onLightChanged() { window.dressFrames() }
        function onMoreChanged() { window.dressFrames() }
    }

    // The window in the colour of the cover that plays: all of it on "Now playing" and in the mini player, a
    // hint elsewhere, so that a page of covers stays a page of covers; nothing beside the visuals, which have colours
    // of their own.
    // The pages of a CD, and those of one album (`ownPicture`: its address), are in the colour of its own picture, all
    // of it, whether it plays or not.
    readonly property bool discMood: stack.currentItem?.ofDisc === true && discColour.file.length > 0 && !desktop.mini
    CoverColour { id: discColour; objectName: "discColour"; file: discs.pictureFile; onToneChanged: if (window.discMood) window.takeTone(350) }
    onDiscMoodChanged: takeTone(350)
    readonly property string ownPicture: desktop.mini ? "" : stack.currentItem?.ownPicture ?? ""
    CoverColour { id: ownColour; objectName: "ownColour"; picture: window.ownPicture; onToneChanged: if (window.ownPicture.length > 0) window.takeTone(350) }
    onOwnPictureChanged: takeTone(350)
    readonly property real mood: !Theme.artTint || Theme.more || (place === "visuals" && !desktop.mini) ? 0 : desktop.mini || (place === "now" && stack.depth === 1) ? 1 : 0.38
    CoverColour { id: coverColour; objectName: "coverColour"; onToneChanged: window.takeTone(900) }
    onMoodChanged: takeTone(350)
    function takeTone(glide) {
        // (Until its picture has been looked at the colour of before stays.)
        const own = ownPicture.length > 0
        if (own && !(ownColour.picture === ownPicture && ownColour.known)) return
        Theme.glide = glide
        Theme.tone = discMood || own ? (own ? ownColour : discColour).tone.times(Theme.artTint && !Theme.more ? 1 : 0) : coverColour.tone.times(mood)
    }
    // (The picture's file comes a moment after the track: until then the colour of before stays.)
    function lookAtCover() {
        const file = playback.coverFile
        if (file.length > 0 || playback.cover.length === 0) coverColour.file = file
        else noCover.restart()
    }
    Timer { id: noCover; interval: 2500; onTriggered: if (playback.coverFile.length === 0) coverColour.file = "" }
    Connections {
        target: playback
        function onTrackChanged() { window.lookAtCover() }
        function onCoverFileChanged() { window.lookAtCover() }
    }

    property bool listeningOnly: false
    readonly property bool focusedPlayer: listeningOnly && (place === "now" || place === "visuals") && stack.depth === 1
    // Keep the live size even when the last resize has yet to reach the saved settings.
    // Leaving focus mode on Now playing must never resize the window.
    readonly property bool onVisualsPage: place === "visuals" && stack.depth === 1
    readonly property bool visualsOnly: focusedPlayer && place === "visuals"
    property bool detached: false
    property string beforeVisuals: "albums"
    property var visualsRestore: null
    function visualsWhole(on) {
        if (on && !listeningOnly) {
            visualsRestore = window.visibility === Window.FullScreen ? null :
                { maximized: window.visibility === Window.Maximized, width: window.width, height: window.height }
            listeningOnly = true
            window.showFullScreen()
        } else if (!on && listeningOnly) {
            listeningOnly = false
        }
    }
    onFocusedPlayerChanged: {
        if (focusedPlayer || !visualsRestore) return
        const restore = visualsRestore
        visualsRestore = null
        if (window.visibility !== Window.FullScreen) return
        // On Wayland a direct change from fullscreen to maximized can leave
        // a normal window. Leave fullscreen first, then request maximization.
        window.showNormal()
        if (restore.maximized) {
            Qt.callLater(function() {
                if (!window.focusedPlayer && window.visibility === Window.Windowed) window.showMaximized()
            })
        } else {
            window.width = restore.width
            window.height = restore.height
        }
    }
    Shortcut {
        sequence: "F11"
        enabled: !floating.contentItem.activeFocus && (window.place === "now" || window.place === "visuals") && stack.depth === 1
        onActivated: window.place === "visuals" ? window.visualsWhole(!window.listeningOnly) : window.listeningOnly = !window.listeningOnly
    }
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
    // is left where it is, so that a click into a long text does not move it. A text that scrolls in
    // a panel of its own (a log, a report) is shown there, and then its panel by the page.
    onActiveFocusItemChanged: showFocused(activeFocusItem)
    function showFocused(item) {
        if (!item || !item.visible) return
        let shown = item.shownWith ?? item, inAPanel = false
        for (let p = item.parent; p; p = p.parent) {
            // (One as tall as all its rows does not move them itself: there it is the row that is shown.)
            if ((p instanceof ListView || p instanceof GridView) && !inFootOf(p, item)) {
                if (p.interactive) shown = p
                continue
            }
            if (!(p instanceof Flickable)) continue
            if (inAPanel && clicking) return           // (the page does not move under a text being marked)
            scrollTo(p, shown)
            shown = p
            inAPanel = true
        }
    }
    // What stands under the last row of a list and goes with the rows (a song's words: the buttons for their times).
    function inFootOf(list, item) {
        if (!list.interactive || !list.footerItem || list.footerPositioning !== ListView.InlineFooter) return false
        for (let i = item; i && i !== list; i = i.parent) if (i === list.footerItem) return true
        return false
    }
    function scrollTo(flick, shown) {
        const top = shown.mapToItem(flick.contentItem, 0, 0).y, bottom = top + shown.height
        const from = flick.contentY, to = flick.contentY + flick.height
        if (top >= from && bottom <= to) return
        const room = 16
        if (shown.height > flick.height - 2 * room && bottom > from && top < to) return
        let want = bottom + room > to ? bottom + room - flick.height : from
        if (top - room < want) want = top - room
        const lowest = flick.originY + Math.max(0, flick.contentHeight - flick.height)
        flick.contentY = Math.min(lowest, Math.max(flick.originY, want))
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
        const made = { albums: albumsPage, tracks: tracksPage, artists: artistsPage, folders: foldersPage }
        if (!made[name]) return null
        if (!keptPages[name]) keptPages[name] = made[name].createObject(pageKeeper)
        return keptPages[name]
    }
    function show(name) {
        leaving(() => {
            listeningOnly = false
            if (name === "visuals") {
                if (place !== name) beforeVisuals = place
                detached = false
            }
            place = name
            searchField.text = ""
            const kept = keptPage(name)
            if (kept && stack.depth > 0 && stack.get(0) === kept) {
                stack.pop(null, StackView.Immediate)
                return
            }
            const pages = { home: homePage, now: nowPage, disc: discPage, playlists: playlistsPage, server: serverPage, radio: radioPage, queue: queuePage, listening: listeningPage, visuals: visualsPage, settings: settingsPage }
            stack.replace(null, kept ?? pages[name] ?? keptPage("albums"), StackView.Immediate)
        })
    }
    function openPlaylist(playlistId) {
        library.openPlaylist(playlistId)
        stack.push(playlistPage, {}, StackView.Immediate)
    }
    // Asks which playlist some tracks, an album or the queue should go into (any page may ask).
    function choosePlaylist(tracks, album, fromQueue) { playlistChooser.ask(tracks, album, fromQueue) }
    // The listener's own words on a track ("track") or an album ("album").
    function editNote(kind, id, name) { if (id > 0) noteEditor.ask(kind, id, name) }
    function openAlbum(albumId) {
        leaving(() => {
            if (stack.currentItem?.albumKey === albumId) return
            stack.currentItem?.note?.()          // (an album's page: where it is, before the other album has the model)
            library.openAlbum(albumId)
            stack.push(albumPage, { albumKey: albumId }, StackView.Immediate)
        })
    }
    // Where what plays is from: its album, the CD in the drive (at the song), or, for a disc that is in no drive any
    // more and for what is of no album of the library, "Now playing".
    function openPlayed() {
        if (playback.albumId > 0) openAlbum(playback.albumId)
        else show(playback.discId.length > 0 && playback.discId === discs.discId ? "disc" : "now")
    }
    // The settings at one of their parts ("general", "library", "output", "sound").
    function showSettings(part) {
        playback.setSetting("settingsTab", part)
        show("settings")
    }
    function openEq() { stack.push(eqPage, {}, StackView.Immediate) }
    // A name for a new equaliser profile that none of the kept ones has.
    function freeEqName() {
        let name = qsTr("My profile")
        for (let i = 2; playback.eqProfiles.indexOf(name) >= 0; ++i) name = qsTr("My profile %1").arg(i)
        return name
    }
    function openReport() { stack.push(reportPage, {}, StackView.Immediate) }
    // What an album and its tracks are called, to be put right.
    // An album's or a playlist's tracks written as files of another kind: what = {albumId, otherForm} or {playlistId}.
    function openConvert(what) { stack.push(convertPage, { what: what }, StackView.Immediate) }
    function openRip() { stack.push(ripPage, {}, StackView.Immediate) }
    function openDiscNames() { stack.push(discNamesPage, {}, StackView.Immediate) }
    function openNames(albumId, asked, lookedUp) { stack.push(namesPage, { albumId: albumId, askAtOnce: asked === true, lookUpAtOnce: lookedUp === true }, StackView.Immediate) }
    // The rule of a playlist that keeps itself: of a new one (no id), or of one that is there.
    function openRule(playlistId, name, rule) { stack.push(rulePage, { playlistId: playlistId, playlistName: name, startRule: rule }, StackView.Immediate) }
    // Resolve names once per library refresh, including on the kept Tracks page.
    // (A plain object, not a Map, which goes through all it holds for each name put in: two
    // seconds for 20,000 artists. The mark in front keeps a name from being taken for a property
    // every object has, "constructor".)
    property var artistIds: ({})
    function artistKey(name) { return "=" + name.trim().toLowerCase() }
    function indexArtists() {
        const names = library.artists.values("name"), people = library.artists.values("personId"), ids = {}
        for (let i = 0; i < names.length; ++i) {
            const key = artistKey(names[i])
            ids[key] = ids[key] !== undefined ? 0 : people[i]
        }
        artistIds = ids
    }
    function artistId(name) { return name ? artistIds[artistKey(name)] ?? 0 : 0 }
    Connections {
        target: library
        function onContentChanged() { window.indexArtists() }
    }
    function related(kind, value) {
        if (!value) return
        leaving(() => {
            if (stack.currentItem?.linkKind === kind && stack.currentItem.linkValue === String(value)) return
            stack.push(relatedPage, { linkKind: kind, linkValue: String(value) }, StackView.Immediate)
        })
    }
    // "Write a note…" for a track of the library, in every menu of a track's row.
    function noteDeeds(id, title) {
        if (!id) return []
        const has = library.trackNote(id).length > 0
        return [{ text: has ? qsTr("Change the note…") : qsTr("Write a note…"), act: () => editNote("track", id, title || "") }]
    }
    function trackLinks(id, album) {
        if (!id) return []
        const data = library.trackLinks(id)
        const links = []
        if (album && data.album > 0)
            links.push({ text: qsTr("Open the album"), act: () => openAlbum(data.album) })
        for (const artist of data.artists || [])
            links.push({ text: qsTr("Tracks by %1").arg(artist), act: () => related("artist", artist) })
        for (const genre of data.genres || [])
            links.push({ text: qsTr("Genre: %1").arg(genre), act: () => related("genre", genre) })
        if (data.year > 0)
            links.push({ text: qsTr("Year: %1").arg(data.year), act: () => related("year", data.year) })
        return links
    }
    Component {
        id: relatedPage
        BrowsePage {
            id: results
            navigationViews: [relatedList]
            required property string linkKind
            required property string linkValue
            readonly property string heading: linkKind === "artist" || linkKind === "credited" ? qsTr("Tracks by %1").arg(linkValue)
                    : linkKind === "year" ? qsTr("Year: %1").arg(linkValue) : qsTr("Genre: %1").arg(linkValue)
            // Its own list, read anew when the library has changed: while the page is shown, or when
            // it is again (a scan of a large library changes it every two seconds).
            property var found: library.relatedTracks(linkKind, linkValue)
            property bool behind: false
            function readAgain() {
                behind = StackView.status !== StackView.Active
                if (!behind) library.readRelated(found, linkKind, linkValue)
            }
            StackView.onActivated: if (behind) readAgain()
            Connections { target: library; function onContentChanged() { results.readAgain() } }
            TrackList {
                id: relatedList
                anchors.fill: parent
                anchors.margins: 12
                withAlbum: true
                model: results.found
                onPlayed: row => playback.playTracks(model.values("trackId"), row)
                onQueued: (trackId, next) => playback.queueTrack(trackId, next)
                onListed: trackId => window.choosePlaylist([trackId], 0, false)
            }
            Label2 { anchors.centerIn: parent; visible: relatedList.count === 0; text: qsTr("No matching tracks") }
        }
    }
    // An artist's page has their albums. Somebody without one of their own (a guest on others', whom
    // the search and the record of what was heard name) has the page of their tracks, a composer
    // the one of their works.
    function openArtist(personId) {
        if (!personId || stack.currentItem?.personKey === personId) return
        const who = library.personPage(personId)
        if (who.page === "artist" || who.page === "credited") { related(who.page, who.name); return }
        if (who.page === "composer") { openComposer(personId); return }
        if (who.page !== "albums") return
        leaving(() => {
            stack.push(artistPage, { personKey: personId }, StackView.Immediate)
        })
    }
    function openComposer(personId) {
        if (stack.currentItem?.composerKey === personId) return
        leaving(() => stack.push(composerPage, { composerKey: personId }, StackView.Immediate))
    }

    Component.onCompleted: {
        indexArtists()
        Theme.compact = playback.setting("compactRows", false)
        Theme.artTint = playback.setting("artTint", true) !== false
        Theme.more = playback.setting("contrast", false) === true
        lookAtCover()
        dressFrames()
        stack.push(keptPage("albums"), {}, StackView.Immediate)
        if (releases.askFirst) Qt.callLater(() => releasesQuestion.open())
        // A page named when the app was started (for looking at it without a screen).
        const page = startPage
        // An ordinary start opens at home, once the library has music (an empty one shows the
        // albums' page, which says where to add a folder).
        if ((page ?? "") === "" && !library.empty) show("home")
        else if (page === "home" || page === "now" || page === "disc" || page === "tracks" || page === "artists" || page === "playlists" || page === "server" || page === "radio" || page === "folders" || page === "queue" || page === "listening" || page === "visuals" || page === "settings") show(page)
        else if (page === "tracks:chosen") {
            // The tracks with several of them chosen (for a picture of the bar that offers what to do with them).
            show("tracks")
            stack.currentItem.chooseOnceThere = 4
        }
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
        else if (page === "settings:backup") {
            showSettings("library")
            Qt.callLater(() => stack.currentItem.showBackups())
        }
        else if (page === "settings:ratings") {
            // The settings with the library's ratings looked at for writing into the files.
            showSettings("library")
            library.planRatings()
        }
        else if (["settings:general", "settings:library", "settings:output", "settings:sound", "settings:about"].indexOf(page) >= 0) showSettings(page.slice(9))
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
        else if (page === "disc:names") {
            show("disc")
            openDiscNames()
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
        close.accepted = false
        if (desktop.keepRunning) window.hide()
        else window.quitAsked()
    }
    // Quitting from the window (its close button, Ctrl+Q, the mini player, the tray's "Quit"): a
    // CD being ripped and files being written are not ended without a question, nor changes on a
    // page that are not kept. (The command line's --quit and a signal end Arietta at once: nobody
    // is there to answer.)
    function quitAsked() {
        const ripping = typeof ripper !== "undefined" && ripper.state.state === "working"
        const writing = library.converting.state === "working"
        const page = stack.currentItem
        if (!ripping && !writing && !(page && page.unkept === true)) {
            Qt.quit()
            return
        }
        // The question is asked in the full window.
        if (desktop.mini) desktop.mini = false
        else if (!window.visible) desktop.showWindow()
        if (ripping) quitQuestion.ask(qsTr("A CD is being ripped: quitting ends the rip where it is, with the tracks that are done."))
        else if (writing) quitQuestion.ask(qsTr("Files are being written: quitting ends the writing where it is, with the files that are done."))
        else leaving(() => Qt.quit())
    }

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
                if (!active) {
                    Qt.callLater(() => { window.clicking = false })
                    return
                }
                window.clicking = true
                window.pressedAt = point.scenePosition
                const typing = window.activeFocusItem
                if (!typing || !(typing instanceof TextInput || typing instanceof TextEdit)) return
                const at = typing.mapFromItem(null, point.scenePosition.x, point.scenePosition.y)
                if (!typing.contains(Qt.point(at.x, at.y))) window.keysOff()
            }
        }
    }

    // A click that brings another page may be the first of a double click, and its second press
    // belongs to what was clicked, not to what the new page has in that place: on an album
    // without a picture that was "Find cover online", which asked MusicBrainz though nobody
    // had. So for as long as a double click may take, a press where the click was is taken here
    // and does what the page before says of a second click (`atSecondClick`), or nothing.
    property bool clicking: false          // from a press until what it did when let go of is done
    property point pressedAt
    function changedUnderTheClick() { if (clicking) secondClick.wait() }    // (also for a page that changes in its place)
    function atSecondClick(act) { if (secondClick.visible) secondClick.act = act }
    // keys: none; what was clicked has its own (this only keeps a second press from what came under it)
    MouseArea {
        id: secondClick
        property var act: null
        property point first
        parent: stack
        anchors.fill: parent
        z: 100
        visible: false
        function wait() {
            act = null
            first = window.pressedAt
            visible = true
            Qt.callLater(waiting.restart)          // (from when the page is there, however long that took)
        }
        onPressed: mouse => {
            const at = mapToItem(null, mouse.x, mouse.y), near = Math.max(5, Qt.styleHints.mouseDoubleClickDistance)
            if (Math.abs(at.x - first.x) > near || Math.abs(at.y - first.y) > near) {
                mouse.accepted = false
                return
            }
            waiting.stop()
            const go = act
            act = null
            if (go) go()
        }
        onReleased: waiting.restart()
        onCanceled: waiting.restart()
        Timer { id: waiting; interval: Qt.styleHints.mouseDoubleClickInterval; onTriggered: secondClick.visible = false }
    }

    // The player's keys (PlayerKeys.qml, the same in the mini player); not Space while something
    // is being typed, where a space is a space.
    Loader {
        active: !floating.contentItem.activeFocus
        sourceComponent: PlayerKeys {
            typing: window.activeFocusItem instanceof TextInput || window.activeFocusItem instanceof TextEdit
            onMiniAsked: desktop.mini = !desktop.mini
            onQuitAsked: window.quitAsked()
        }
    }
    Shortcut {
        sequences: ["Ctrl+F", "/"]
        onActivated: {
            window.listeningOnly = false
            if (stack.currentItem?.searchSettings) stack.currentItem.searchSettings()
            else searchField.forceActiveFocus()
        }
    }
    readonly property bool canGoBack: stack.depth > 1 || (stack.currentItem?.canGoUp ?? false)
    function goBack(keyboard) {
        const page = stack.currentItem
        // (Asked first, the page may be gone by itself before the answer.)
        if (stack.depth > 1) window.leaving(() => { if (stack.currentItem === page) stack.pop(StackView.Immediate) })
        else if (stack.currentItem?.canGoUp) stack.currentItem.goUp(keyboard)
    }
    // Escape: the search emptied; the keys taken off the control they are
    // on (so that the space bar plays and pauses again); back from a page.
    Shortcut {
        sequence: "Escape"
        enabled: !floating.contentItem.activeFocus
        onActivated: {
            if (window.focusedPlayer) window.listeningOnly = false
            else if (searchField.text.length > 0) searchField.text = ""
            else if (window.keysOnAControl()) window.keysOff()
            else if (window.canGoBack) window.goBack(true)
            searchField.focus = false
        }
    }
    Shortcut { sequence: "Alt+Left"; enabled: window.canGoBack; onActivated: window.goBack(true) }

    RowLayout {
        anchors.fill: parent
        anchors.bottomMargin: nowBar.visible ? nowBar.height : 0
        spacing: 0

        // The rail.
        Rectangle {
            visible: !window.focusedPlayer
            id: rail
            // How far its words stand apart: as far as there is room for all of them, since a CD in the drive and a
            // server of one's own add one each. ("Settings", the last, went under the player's bar with both in a
            // window of 1280 by 800.) The library's numbers above it are shown where the words keep their distance.
            readonly property real free: height - 40 - mark.implicitHeight - settingsWord.implicitHeight - (handedOver.visible ? handedOver.implicitHeight : 0)
                                         - places.count * railFace.height
            readonly property real besideNumbers: (free - numbers.implicitHeight - 8) / (places.count + 1)
            readonly property real gap: Math.max(2, Math.min(22, Math.floor(besideNumbers >= 16 ? besideNumbers : free / (places.count + 1))))
            FontMetrics { id: railFace; font.family: Theme.face; font.pixelSize: 17 }
            Layout.preferredWidth: 200
            Layout.fillHeight: true
            color: Theme.deep
            // Where one is: a bar at the window's edge, beside the word.
            component Here: Rectangle {
                x: -20
                width: 4
                height: parent.height
                color: Theme.signal
            }
            Rectangle { anchors.right: parent.right; width: 1; height: parent.height; color: Theme.line }
            ColumnLayout {
                anchors.fill: parent
                anchors.margins: 20
                spacing: 0
                Image {
                    id: mark
                    source: Theme.logotype
                    sourceSize.width: 150
                    Layout.bottomMargin: rail.gap
                    opacity: markPress.containsMouse ? 0.8 : 1
                    // As on most pages of the web: the name leads to the first page.
                    Press {
                        id: markPress
                        anchors.margins: -6
                        name: qsTr("Arietta, to the home page")
                        onActivated: window.show("home")
                    }
                }
                Repeater {
                    id: places
                    // A CD in the drive (or one being read, or a drive that may not be opened) has a page of its own.
                    model: [{ name: "home", word: qsTr("Home") }, { name: "now", word: qsTr("Now playing") }, { name: "visuals", word: qsTr("Visuals") }].concat(discs.present || discs.state !== "" ? [{ name: "disc", word: qsTr("CD") }] : []).concat([{ name: "albums", word: qsTr("Albums") }, { name: "tracks", word: qsTr("Tracks") }, { name: "artists", word: qsTr("Artists") }, { name: "playlists", word: qsTr("Playlists") }].concat(servers.kept.count > 0 ? [{ name: "server", word: qsTr("Server") }] : []).concat([
                            { name: "radio", word: qsTr("Radio") }, { name: "folders", word: qsTr("Folders") }, { name: "queue", word: qsTr("Queue") }, { name: "listening", word: qsTr("Listening") }]))
                    Text {
                        textFormat: Text.PlainText
                        Accessible.ignored: true
                        required property var modelData
                        readonly property bool here: (stack.currentItem?.personKey ? "artists" : window.place) === modelData.name && searchField.text.length === 0
                        Layout.fillWidth: true
                        Layout.preferredHeight: railFace.height + rail.gap
                        verticalAlignment: Text.AlignVCenter
                        text: modelData.word
                        color: here ? Theme.signal : railArea.containsMouse ? Theme.paper : Theme.dim
                        font.family: Theme.face
                        font.pixelSize: 17
                        Here { visible: parent.here }
                        Press { id: railArea; role: Accessible.PageTab; checkable: true; checked: parent.here; ring: -2; onActivated: window.show(modelData.name) }
                    }
                }
                Item { Layout.fillHeight: true }
                // Music handed over from outside is being read (a large folder takes a moment).
                Label2 {
                    id: handedOver
                    Layout.fillWidth: true
                    visible: playback.opening
                    text: qsTr("Reading what was handed over")
                    color: Theme.signal
                    wrapMode: Text.Wrap
                }
                Label2 {
                    id: numbers
                    Layout.fillWidth: true
                    visible: rail.besideNumbers >= 16
                    text: library.summary.split(" · ").join("\n")
                    lineHeight: 1.3
                    wrapMode: Text.Wrap
                    color: Theme.faint
                }
                Text {
                    id: settingsWord
                    textFormat: Text.PlainText
                    Accessible.ignored: true
                    Layout.fillWidth: true
                    topPadding: 12
                    text: qsTr("Settings")
                    color: window.place === "settings" ? Theme.signal : settingsArea.containsMouse ? Theme.paper : Theme.dim
                    font.family: Theme.face
                    font.pixelSize: 15
                    Here { visible: window.place === "settings" }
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
                id: head
                // What the page's heading and the search have between them beside the buttons there.
                readonly property real room: width - [backWord, focusButton, paceButton, popButton, wholeButton].reduce((sum, item) => sum + (item.visible ? item.implicitWidth + spacing : 0), spacing)
                Layout.fillWidth: true
                visible: !window.focusedPlayer
                Layout.preferredHeight: 60
                Layout.leftMargin: 20
                Layout.rightMargin: 20
                spacing: 14
                Label2 {
                    id: backWord
                    Accessible.ignored: true
                    visible: window.canGoBack
                    text: qsTr("← back")
                    caps: true
                    color: backArea.containsMouse ? Theme.signal : Theme.dim
                    Press { id: backArea; anchors.margins: -8; name: qsTr("Back"); onActivated: window.goBack(activeFocus) }
                }
                Text {
                    id: pageHeading
                    textFormat: Text.PlainText
                    Layout.fillWidth: true
                    text: stack.currentItem ? stack.currentItem.heading : ""
                    color: Theme.paper
                    font.family: Theme.face
                    font.pixelSize: Theme.large
                    // In a small window a long heading takes room from the search, then gets a little smaller.
                    fontSizeMode: Text.HorizontalFit
                    minimumPixelSize: 17
                    font.weight: Font.Light
                    elide: Text.ElideRight
                }
                TextButton {
                    id: focusButton
                    visible: window.place === "now" && stack.depth === 1
                    text: qsTr("Focus")
                    name: qsTr("Hide navigation (F11)")
                    onClicked: window.listeningOnly = true
                }
                // The way to the other kind of picture. Says what a press does, not what is on; in a small window in one word.
                TextButton {
                    id: paceButton
                    objectName: "paceSwitch"
                    readonly property var page: window.onVisualsPage ? stack.currentItem : null
                    readonly property bool lively: page?.lively === true
                    readonly property string whole: lively ? qsTr("Calm") : qsTr("Lively (may flash)")
                    visible: page !== null && page?.asks === false
                    text: paceWords.advanceWidth + 28 <= head.width - pageHeading.implicitWidth - popButton.implicitWidth - wholeButton.implicitWidth - 4 * head.spacing - 120 ? whole : lively ? qsTr("Calm") : qsTr("Lively")
                    name: whole
                    tip: lively ? qsTr("Holds the pictures back wherever they would flash too often.")
                                : qsTr("Quicker and brighter. With some music it flashes many times a second, which can trigger seizures in people with photosensitive epilepsy, even in some who never had one before.")
                    onClicked: page.setPace(lively ? "calm" : "fast")
                    TextMetrics { id: paceWords; text: paceButton.whole; font.family: Theme.face; font.pixelSize: Theme.small; font.capitalization: Font.AllUppercase; font.letterSpacing: 1.2 }
                }
                TextButton {
                    id: popButton
                    objectName: "popVisual"
                    visible: window.onVisualsPage
                    text: qsTr("Pop out")
                    name: qsTr("Show the visualizer in a separate window")
                    onClicked: {
                        window.show(window.beforeVisuals)
                        window.detached = true
                    }
                }
                TextButton {
                    id: wholeButton
                    visible: window.onVisualsPage
                    text: qsTr("Whole screen")
                    name: qsTr("Whole screen (F); Escape comes back")
                    onClicked: window.visualsWhole(true)
                }
                Rectangle {
                    Layout.preferredWidth: Math.max(120, Math.min(280, head.room - pageHeading.implicitWidth))
                    Layout.preferredHeight: 34
                    color: Theme.panel
                    border.color: searchField.activeFocus ? Theme.signal : Theme.line
                    HoverHandler { cursorShape: Qt.IBeamCursor }
                    TapHandler { onTapped: searchField.forceActiveFocus() }
                    ClearMark {
                        id: searchClear
                        z: 1
                        visible: searchField.text.length > 0
                        anchors.right: parent.right
                        anchors.rightMargin: 6
                        anchors.verticalCenter: parent.verticalCenter
                        onCleared: {
                            searchField.text = ""
                            searchField.forceActiveFocus()
                        }
                    }
                    TextInput {
                        id: searchField
                        property bool pending: false
                        // showSearch replaces the track model last, even for an empty answer.
                        Connections {
                            target: library.foundTracks
                            function onModelReset() { searchField.pending = false }
                        }
                        activeFocusOnTab: true
                        Accessible.name: qsTr("Search")
                        selectByMouse: true
                        anchors.fill: parent
                        anchors.leftMargin: 12
                        anchors.rightMargin: searchClear.visible ? searchClear.width + 10 : 12
                        verticalAlignment: TextInput.AlignVCenter
                        color: Theme.paper
                        selectionColor: Theme.signal
                        selectedTextColor: Theme.night
                        font.pixelSize: Theme.normal
                        clip: true
                        Keys.onPressed: event => searchEdit.keys(event)
                        EditMenu { id: searchEdit }
                        // The search goes on as one types, once the typing pauses.
                        // Discard any late answer as soon as the text changes;
                        // with nothing typed, the page from before is back.
                        onTextChanged: {
                            pending = text.trim().length > 0
                            library.cancelSearch()
                            if (text.trim().length > 0) {
                                searchSoon.restart()
                                if (!(stack.currentItem && stack.currentItem.isSearch === true)) window.leaving(() => stack.push(searchPage, {}, StackView.Immediate))
                            } else {
                                searchSoon.stop()
                                if (stack.currentItem && stack.currentItem.isSearch === true) stack.pop(StackView.Immediate)
                            }
                        }
                        Timer {
                            id: searchSoon
                            interval: 100
                            onTriggered: if (searchField.text.trim().length > 0) library.search(searchField.text)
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
            Rectangle { visible: !window.visualsOnly; Layout.fillWidth: true; Layout.preferredHeight: 1; color: Theme.line }
            Item {
                Layout.fillWidth: true
                Layout.fillHeight: true
                StackView {
                    id: stack
                    objectName: "pages"
                    // What comes and goes below takes its room from the page, but lies over a picture to the music, which
                    // would jump to another size each time.
                    width: parent.width
                    height: parent.height + (currentItem && currentItem.keepsItsSize === true ? below : 0)
                    readonly property real below: (scanStrip.visible ? scanStrip.height : 0) + (said.visible ? said.height : 0)
                    clip: true
                    onCurrentItemChanged: window.changedUnderTheClick()
                }
                Binding { target: stack.currentItem; when: stack.currentItem !== null && stack.currentItem.keepsItsSize === true; property: "covered"; value: stack.below }
            }
            // A scan of the library, on every page while it runs: what it is doing, and how far it has
            // read the files it has to read (a bar that moves back and forth while that is not known).
            Rectangle {
                id: scanStrip
                Layout.fillWidth: true
                Layout.preferredHeight: visible ? scanWords.implicitHeight + 24 : 0
                visible: library.scanning && !window.visualsOnly
                color: Theme.raised
                Accessible.role: Accessible.ProgressBar
                Accessible.name: qsTr("Scanning the library")
                Accessible.description: library.scanText
                Rectangle {
                    id: scanTrack
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.top: parent.top
                    height: 3
                    color: Theme.line
                    Rectangle {
                        readonly property bool known: library.scanProgress >= 0
                        height: parent.height
                        color: Theme.signal
                        width: known ? parent.width * library.scanProgress : parent.width / 5
                        x: known ? 0 : sweep
                        property real sweep: 0
                        SequentialAnimation on sweep {
                            running: scanStrip.visible && library.scanProgress < 0
                            loops: Animation.Infinite
                            NumberAnimation { from: 0; to: scanTrack.width * 4 / 5; duration: 1100; easing.type: Easing.InOutSine }
                            NumberAnimation { from: scanTrack.width * 4 / 5; to: 0; duration: 1100; easing.type: Easing.InOutSine }
                        }
                    }
                }
                RowLayout {
                    id: scanWords
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.margins: 16
                    anchors.verticalCenter: parent.verticalCenter
                    anchors.verticalCenterOffset: 1
                    spacing: 14
                    Label2 {
                        Accessible.ignored: true
                        text: qsTr("Scanning the library")
                        color: Theme.paper
                        font.bold: true
                        font.pixelSize: Theme.small + 1
                    }
                    Label2 {
                        Accessible.ignored: true
                        Layout.fillWidth: true
                        text: library.scanText
                        color: Theme.dim
                        elide: Text.ElideRight
                        font.pixelSize: Theme.small + 1
                    }
                    Label2 {
                        Accessible.ignored: true
                        visible: library.scanProgress >= 0
                        text: qsTr("%1 %").arg(Math.floor(library.scanProgress * 100).toLocaleString(Qt.locale(), "f", 0))
                        color: Theme.signal
                        font.pixelSize: Theme.small + 1
                    }
                }
            }
            // Something the player had to say (a file that could not be played, a conversion), or the library.
            Rectangle {
                id: said
                objectName: "said"
                Layout.fillWidth: true
                Layout.preferredHeight: visible ? notice.implicitHeight + 20 : 0
                visible: notice.text.length > 0 && !window.visualsOnly
                color: Theme.raised
                Label2 {
                    id: notice
                    anchors.left: parent.left
                    anchors.right: noticeAction.visible ? noticeAction.left : dismiss.left
                    anchors.margins: 16
                    anchors.verticalCenter: parent.verticalCenter
                    // Said to a screen reader as it comes, whatever the keys are on.
                    onTextChanged: if (text.length > 0) Accessible.announce(text)
                    text: playback.message.length > 0 ? playback.message : library.notice
                    color: Theme.paper
                    wrapMode: Text.Wrap
                    font.pixelSize: Theme.small + 1
                }
                // Where what was said leads (the report, where what interrupted the sound is counted).
                TextButton {
                    id: noticeAction
                    z: 1
                    visible: playback.message.length > 0 && playback.messageAction === "report"
                    anchors.right: dismiss.left
                    anchors.rightMargin: 16
                    anchors.verticalCenter: parent.verticalCenter
                    text: qsTr("Details")
                    onClicked: {
                        playback.dismissMessage()
                        // (Asked once about what the page holds, not left with the report under the question.)
                        window.leaving(() => {
                            window.showSettings("output")
                            window.openReport()
                        })
                    }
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
        objectName: "nowBar"
        visible: !window.visualsOnly
        focusedPlayer: window.focusedPlayer
        onOutputSettingsAsked: window.showSettings("output")
        // (An equaliser changed and not kept belongs to the output that is left: asked first.)
        onOutputAsked: (kind, id) => window.leaving(() => playback.chooseOutput(kind, id))
        onExitFocus: window.listeningOnly = false
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        onPlayedAsked: window.openPlayed()
        onQueueAsked: window.show("queue")
        onNowAsked: window.show("now")
        onMiniAsked: desktop.mini = true
    }

    // A resizable companion while browsing. Returning to Visuals brings
    // the picture back to the main window. Only one view owns the tap.
    Window {
        id: floating
        objectName: "floatingVisual"
        transientParent: window
        title: qsTr("Visuals") + qsTr(" · Arietta")
        color: "#131316"
        width: 560
        height: 315
        minimumWidth: 320
        minimumHeight: 180
        visible: window.detached && window.visible && window.visibility !== Window.Minimized && !window.focusedPlayer
        onClosing: close => {
            close.accepted = false
            window.detached = false
        }
        function expand() {
            window.show("visuals")
            if (window.onVisualsPage) window.visualsWhole(true)
        }
        Loader {
            anchors.fill: parent
            active: floating.visible && floating.visibility !== Window.Minimized
            sourceComponent: VisualsPage {
                compact: true
                onWholeScreenAsked: floating.expand()
            }
        }
        // A transient window can share its parent's active state. Only
        // take keys when focus actually belongs to the floating picture.
        Shortcut { sequence: "Escape"; enabled: floating.contentItem.activeFocus; onActivated: window.detached = false }
        Shortcut { sequence: "F11"; enabled: floating.contentItem.activeFocus; onActivated: floating.expand() }
        Loader {
            active: floating.contentItem.activeFocus
            sourceComponent: PlayerKeys {
                onMiniAsked: desktop.mini = true
                onQuitAsked: window.quitAsked()
            }
        }
    }

    // The mini player (MiniPlayer.qml): shown in this window's place, never beside it (desktop.h
    // does the change). main.cpp finds it by this name to place it and keep its place.
    readonly property var miniPlayer: mini
    MiniPlayer {
        id: mini
        // Back to the full window, on a page of it ("now", or "played": openPlayed()) or as it was left.
        onFullAsked: page => {
            desktop.mini = false
            if (page === "played") window.openPlayed()
            else if (page.length > 0) window.show(page)
        }
        onQuitAsked: window.quitAsked()
    }

    Component { id: albumsPage; AlbumsPage { onAlbumOpened: albumId => window.openAlbum(albumId) } }
    Component { id: tracksPage; TracksPage { onAlbumOpened: albumId => window.openAlbum(albumId) } }
    // Where the kept pages are while another is shown.
    Item { id: pageKeeper; visible: false }
    Component { id: albumPage; AlbumPage {} }
    Component { id: artistsPage; ArtistsPage { onArtistOpened: personId => window.openArtist(personId); onComposerOpened: personId => window.openComposer(personId) } }
    Component { id: composerPage; ComposerPage { onAlbumOpened: albumId => window.openAlbum(albumId) } }
    Component { id: artistPage; ArtistPage { onAlbumOpened: albumId => window.openAlbum(albumId) } }
    Component {
        id: searchPage
        SearchPage {
            pending: searchField.pending
            onAlbumOpened: albumId => window.openAlbum(albumId)
            onArtistOpened: personId => window.openArtist(personId)
        }
    }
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
    Component {
        id: visualsPage
        VisualsPage {
            wholeScreen: window.visualsOnly
            onWholeScreenAsked: window.visualsWhole(!window.listeningOnly)
        }
    }
    Component { id: listeningPage; ListeningPage { onAlbumOpened: albumId => window.openAlbum(albumId); onArtistOpened: personId => window.openArtist(personId) } }
    Component { id: queuePage; QueuePage {} }
    Component { id: eqPage; EqPage {} }
    Component { id: reportPage; ReportPage {} }
    Component {
        id: namesPage
        NamesPage {
            id: editedNames
            // Kept: back to the album, which may be another one now that its name is another. With
            // another page opened on this one meanwhile, that one stays (it was closed).
            onKept: albumId => {
                if (stack.currentItem !== editedNames) {
                    editedNames.albumId = albumId
                    editedNames.load()
                    return
                }
                stack.pop(StackView.Immediate)
                if (stack.currentItem?.albumKey !== undefined) stack.currentItem.albumKey = albumId
                library.openAlbum(albumId)
            }
        }
    }
    Component { id: convertPage; ConvertPage {} }
    Component { id: ripPage; RipPage {} }
    Component { id: discNamesPage; DiscNamesPage {} }
    Component { id: nowPage; NowPage {} }
    Component { id: homePage; HomePage { onAlbumOpened: albumId => window.openAlbum(albumId) } }
    Component { id: discPage; DiscPage {} }
    PlaylistChooser { id: playlistChooser; objectName: "playlistChooser" }
    NoteEditor { id: noteEditor; objectName: "noteEditor" }
    // What is to become of changes that are not kept, asked when their page is about to be left.
    Popup {
        id: unkeptQuestion
        objectName: "unkeptQuestion"
        property var page: null
        property var then: null
        function ask(aPage, andThen) {
            page = aPage
            then = andThen
            open()
        }
        function answer(keep) {
            // A page that cannot keep what it holds says so (false), and is not left.
            if (page && keep && page.keep() === false) {
                then = null
                close()
                return
            }
            if (page && !keep) page.asItWas()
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
    // Whether Arietta may look for a newer release (asked once, where nothing else tells of one: release_watch.h).
    Popup {
        id: releasesQuestion
        objectName: "releasesQuestion"
        // Not modal: music dropped on the window, or a click on it, need not wait for the answer.
        modal: false
        dim: true
        focus: true
        anchors.centerIn: Overlay.overlay
        width: 480
        padding: 18
        closePolicy: Popup.CloseOnEscape
        onClosed: if (releases.askFirst) releases.answerFirst(false)
        onOpened: yesToReleases.take()
        background: Rectangle { color: Theme.panel; border.color: Theme.line }
        Overlay.modeless: Rectangle { color: "#99000000" }
        contentItem: Column {
            spacing: 14
            Label2 { text: qsTr("New releases"); caps: true; color: Theme.signal }
            Text {
                textFormat: Text.PlainText
                width: parent.width
                wrapMode: Text.Wrap
                text: qsTr("Should Arietta tell you when a new version is out? It would ask GitHub once a day, sending nothing but its name and version, and download nothing. You can change this under Settings, General.")
                color: Theme.paper
                font.pixelSize: Theme.normal
            }
            Row {
                spacing: 8
                TextButton { id: yesToReleases; text: qsTr("Yes, tell me"); strong: true; onClicked: { releases.answerFirst(true); releasesQuestion.close() } }
                TextButton { text: qsTr("No"); onClicked: { releases.answerFirst(false); releasesQuestion.close() } }
            }
        }
    }
    // Whether to quit while a CD is ripped or files are written.
    Popup {
        id: quitQuestion
        objectName: "quitQuestion"
        property string what: ""
        function ask(words) {
            what = words
            open()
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
            Label2 { text: qsTr("Quit Arietta?"); caps: true; color: Theme.signal }
            Text {
                textFormat: Text.PlainText
                width: parent.width
                wrapMode: Text.Wrap
                text: quitQuestion.what
                color: Theme.paper
                font.pixelSize: Theme.normal
            }
            Row {
                spacing: 8
                TextButton { text: qsTr("Stay"); strong: true; onClicked: quitQuestion.close() }
                TextButton { text: qsTr("Quit"); onClicked: { quitQuestion.close(); window.leaving(() => Qt.quit()) } }
            }
        }
    }
    Component { id: settingsPage; SettingsPage {} }
}
