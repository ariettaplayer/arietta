// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls.Basic

// Music on a server of the listener's own (servers.h): its albums, its artists, an artist's
// albums, an album's songs and what a search found, played and queued as the library's are.
// Nothing is asked of a server but what this page shows and what plays. Names are the server's
// words: shown as plain text, never as markup.
Item {
    id: page
    readonly property string heading: qsTr("Server")
    property string found: "songs"             // what of a search is shown: songs, albums or artists
    readonly property string view: servers.view
    readonly property string ownPicture: view === "album" ? servers.headingPicture : ""      // (the window is in its colour)
    readonly property bool songsShown: view === "album" || (view === "search" && found === "songs")
    readonly property bool albumsShown: view === "albums" || view === "artist" || (view === "search" && found === "albums")
    readonly property bool artistsShown: view === "artists" || (view === "search" && found === "artists")
    // Where the lists begin: under what stands above them, with a line more where its buttons need one.
    readonly property int listTop: (view === "album" ? 214 + deeds.height - 42 : view === "search" ? 160 + kinds.height - 42 : view === "artist" ? 150 : 96)
                                   + views.height - 34

    Component.onCompleted: if (servers.shown === "" && servers.kept.count > 0) servers.show(servers.kept.value(0, "key"))

    // The keys go along from the list that is left to the one that is shown: on its first row on the way
    // in, on the row that was left on the way back.
    onViewChanged: Qt.callLater(keysFollow)
    onFoundChanged: Qt.callLater(keysFollow)
    function keysFollow() {
        const lists = [artistList, albumList, songList]
        const left = lists.findIndex(l => l.activeFocus), now = lists.findIndex(l => l.visible)
        if (left < 0 || now < 0 || left === now) return
        if (now > left) lists[now].currentIndex = 0
        lists[now].forceActiveFocus(Qt.TabFocusReason)
    }

    function look() {
        if (looked.text.trim().length === 0) return
        page.found = "songs"
        servers.search(looked.text)
    }

    // What to look at: the server (where there are several), its albums or artists, a search.
    Flow {
        id: views
        x: Theme.edge
        y: 16
        width: parent.width - 2 * Theme.edge
        spacing: 8
        Repeater {
            model: servers.kept.count > 1 ? servers.kept : null
            TextButton {
                choice: true
                required property var model
                text: model.name
                name: qsTr("The music on %1").arg(model.name)
                role: Accessible.PageTab
                lit: servers.shown === model.key
                onClicked: servers.show(model.key)
            }
        }
        TextButton { choice: true; text: qsTr("Albums"); role: Accessible.PageTab; lit: page.view === "albums"; visible: servers.shown !== ""; onClicked: servers.showAlbums() }
        TextButton { choice: true; text: qsTr("Artists"); role: Accessible.PageTab; lit: page.view === "artists"; visible: servers.shown !== ""; onClicked: servers.showArtists() }
        Field {
            id: looked
            least: 300
            visible: servers.shown !== ""
            hint: qsTr("Words of a name on the server")
            clearable: true
            onAccepted: page.look()
        }
        TextButton { text: qsTr("Look"); name: qsTr("Look on the server"); visible: servers.shown !== ""; onClicked: page.look() }
        TextButton { text: qsTr("Back"); visible: servers.canGoBack; onClicked: servers.goBack() }
    }

    Label2 {
        anchors.centerIn: parent
        width: parent.width - 80
        visible: servers.kept.count === 0
        horizontalAlignment: Text.AlignHCenter
        wrapMode: Text.Wrap
        text: qsTr("No server yet.\nA server of your own, Jellyfin or one that speaks the Subsonic API (Navidrome, Gonic, Airsonic, Ampache and others), is added under Settings, Library, with its address, your name there and your password.")
        font.pixelSize: Theme.normal + 2
        lineHeight: 1.4
    }

    // An artist's name, an album with its picture and what can be done with it, or what was looked for.
    Item {
        id: head
        x: Theme.edge
        y: views.y + views.height + 12
        width: parent.width - 2 * Theme.edge
        height: page.listTop - y
        visible: page.view === "artist" || page.view === "album" || page.view === "search"
        Image {
            id: albumPicture
            visible: page.view === "album" && status === Image.Ready
            width: 128
            height: 128
            sourceSize: Qt.size(160, 160)
            fillMode: Image.PreserveAspectFit
            source: page.view === "album" ? servers.headingPicture : ""
            asynchronous: true
            Accessible.ignored: true
        }
        Column {
            x: page.view === "album" && albumPicture.visible ? 148 : 0
            width: parent.width - x
            spacing: 6
            Text {
                width: parent.width
                text: page.view === "search" ? qsTr("Found for “%1”").arg(servers.heading) : servers.heading
                textFormat: Text.PlainText
                color: Theme.paper
                font.pixelSize: Theme.normal + 8
                elide: Text.ElideRight
            }
            Text {
                width: parent.width
                visible: page.view === "album" && text.length > 0
                text: servers.headingBy
                textFormat: Text.PlainText
                color: Theme.dim
                font.pixelSize: Theme.normal + 1
                elide: Text.ElideRight
            }
            Flow {
                id: deeds
                width: parent.width
                visible: page.view === "album"
                spacing: 8
                topPadding: 8
                TextButton { text: qsTr("Play"); name: qsTr("Play the album"); strong: true; enabledNow: servers.tracks.count > 0; onClicked: servers.playTracks(0) }
                TextButton { text: qsTr("Play next"); name: qsTr("Play the album next"); enabledNow: servers.tracks.count > 0; onClicked: servers.queueTracks(-1, true) }
                TextButton { text: qsTr("Add to the queue"); name: qsTr("Add the album to the queue"); enabledNow: servers.tracks.count > 0; onClicked: servers.queueTracks(-1, false) }
            }
            Flow {
                id: kinds
                width: parent.width
                visible: page.view === "search"
                spacing: 8
                topPadding: 8
                TextButton { choice: true; text: qsTr("Songs (%1)").arg(servers.tracks.count); role: Accessible.PageTab; lit: page.found === "songs"; onClicked: page.found = "songs" }
                TextButton { choice: true; text: qsTr("Albums (%1)").arg(servers.albums.count); role: Accessible.PageTab; lit: page.found === "albums"; onClicked: page.found = "albums" }
                TextButton { choice: true; text: qsTr("Artists (%1)").arg(servers.artists.count); role: Accessible.PageTab; lit: page.found === "artists"; onClicked: page.found = "artists" }
            }
        }
    }

    Label2 {
        x: Theme.edge
        y: page.listTop - 26
        width: parent.width - 52
        visible: servers.said.length > 0 || servers.busy
        text: servers.busy ? qsTr("Asking the server…") : servers.said
        textFormat: Text.PlainText
        color: servers.failed ? Theme.signal : Theme.dim
        elide: Text.ElideRight
    }

    // --- The albums (of the server, of an artist, found) ------------------------------------
    KeyedList {
        id: albumList
        anchors.fill: parent
        anchors.margins: Theme.edge - 12
        anchors.topMargin: page.listTop
        visible: page.albumsShown
        model: servers.albums
        name: qsTr("Albums on the server")
        onChosen: index => servers.openAlbum(currentItem.albumKey)
        onMenuAsked: (index, over) => {
            const id = over.albumKey
            offer([{ text: qsTr("Open"), act: () => servers.openAlbum(id) },
                   { text: qsTr("Play"), act: () => servers.playAlbum(id) },
                   { text: qsTr("Play next"), act: () => servers.queueAlbum(id, true) },
                   { text: qsTr("Add to the queue"), act: () => servers.queueAlbum(id, false) }], over)
        }
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }
        delegate: Rectangle {
            id: albumRow
            required property string key
            required property string name
            required property string artist
            required property int year
            required property int songs
            required property double seconds
            required property string picture
            required property int index
            readonly property string albumKey: key
            width: albumList.width
            height: 52
            color: albumOver.hovered ? Theme.raised : "transparent"
            Accessible.role: Accessible.ListItem
            Accessible.name: [albumRow.name, albumRow.artist].concat(albumRow.year > 0 ? [albumRow.year] : []).concat(albumRow.songs > 0 ? [qsTr("%n track(s)", "", albumRow.songs)] : []).join(", ")
            Accessible.focusable: true
            Accessible.selected: ListView.isCurrentItem
            Accessible.onPressAction: servers.openAlbum(albumRow.key)
            Ring { shown: albumRow.ListView.isCurrentItem && albumList.keysHere }
            TapHandler { acceptedButtons: Qt.RightButton; onTapped: albumList.rightClickedAt(albumRow.index, albumRow) }
            Image {
                id: thumb
                x: 12
                anchors.verticalCenter: parent.verticalCenter
                width: 40
                height: 40
                sourceSize: Qt.size(80, 80)
                fillMode: Image.PreserveAspectFit
                source: servers.picture(albumRow.picture)
                asynchronous: true
                Accessible.ignored: true
            }
            Text {
                id: albumName
                anchors.left: thumb.right
                anchors.leftMargin: 14
                anchors.verticalCenter: parent.verticalCenter
                width: Math.min(implicitWidth, (parent.width - 420) / 2)
                text: albumRow.name
                textFormat: Text.PlainText
                color: Theme.paper
                font.pixelSize: Theme.normal + 1
                elide: Text.ElideRight
            }
            Text {
                anchors.left: albumName.right
                anchors.leftMargin: 14
                anchors.right: albumWords.left
                anchors.rightMargin: 14
                anchors.verticalCenter: parent.verticalCenter
                text: albumRow.artist + (albumRow.year > 0 ? "  ·  " + albumRow.year : "")
                textFormat: Text.PlainText
                color: Theme.dim
                font.pixelSize: Theme.normal
                elide: Text.ElideRight
            }
            // keys: Enter, the list's
            MouseArea { anchors.fill: parent; onClicked: albumList.clickedAt(albumRow.index); onDoubleClicked: servers.openAlbum(albumRow.key) }
            Row {
                id: albumWords
                anchors.right: parent.right
                anchors.rightMargin: 18
                anchors.verticalCenter: parent.verticalCenter
                spacing: 16
                Repeater {
                    model: [{ word: qsTr("play"), what: 0 }, { word: qsTr("next"), what: 1 }, { word: qsTr("+ queue"), what: 2 }]
                    Label2 {
                        required property var modelData
                        visible: albumOver.hovered
                        text: modelData.word
                        caps: true
                        color: albumWordArea.containsMouse ? Theme.signal : Theme.dim
                        // keys: the row's menu
                        MouseArea {
                            id: albumWordArea
                            anchors.fill: parent
                            anchors.margins: -6
                            hoverEnabled: true
                            onClicked: {
                                if (modelData.what === 0) servers.playAlbum(albumRow.key)
                                else servers.queueAlbum(albumRow.key, modelData.what === 1)
                            }
                        }
                    }
                }
                Label2 {
                    width: 120
                    horizontalAlignment: Text.AlignRight
                    text: albumRow.songs > 0 ? qsTr("%n track(s)", "", albumRow.songs) : ""
                }
            }
            HoverHandler { id: albumOver }
        }
    }

    // --- The artists (of the server, found) -------------------------------------------------
    KeyedList {
        id: artistList
        anchors.fill: parent
        anchors.margins: Theme.edge - 12
        anchors.topMargin: page.listTop
        visible: page.artistsShown
        model: servers.artists
        name: qsTr("Artists on the server")
        onChosen: index => servers.openArtist(currentItem.artistKey)
        onMenuAsked: (index, over) => {
            const id = over.artistKey
            offer([{ text: qsTr("Open"), act: () => servers.openArtist(id) }], over)
        }
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }
        delegate: Rectangle {
            id: artistRow
            required property string key
            required property string name
            required property int albums
            required property int index
            readonly property string artistKey: key
            width: artistList.width
            height: 40
            color: artistOver.hovered ? Theme.raised : "transparent"
            Accessible.role: Accessible.ListItem
            Accessible.name: [artistRow.name].concat(artistRow.albums > 0 ? [qsTr("%n album(s)", "", artistRow.albums)] : []).join(", ")
            Accessible.focusable: true
            Accessible.selected: ListView.isCurrentItem
            Accessible.onPressAction: servers.openArtist(artistRow.key)
            Ring { shown: artistRow.ListView.isCurrentItem && artistList.keysHere }
            TapHandler { acceptedButtons: Qt.RightButton; onTapped: artistList.rightClickedAt(artistRow.index, artistRow) }
            Text {
                x: 12
                anchors.verticalCenter: parent.verticalCenter
                width: parent.width - 180
                text: artistRow.name
                textFormat: Text.PlainText
                color: Theme.paper
                font.pixelSize: Theme.normal + 1
                elide: Text.ElideRight
            }
            Label2 {
                anchors.right: parent.right
                anchors.rightMargin: 18
                anchors.verticalCenter: parent.verticalCenter
                text: artistRow.albums > 0 ? qsTr("%n album(s)", "", artistRow.albums) : ""
            }
            // keys: Enter, the list's
            MouseArea { anchors.fill: parent; onClicked: artistList.clickedAt(artistRow.index); onDoubleClicked: servers.openArtist(artistRow.key) }
            HoverHandler { id: artistOver }
        }
    }

    // --- The songs (of an album, found) -----------------------------------------------------
    KeyedList {
        id: songList
        anchors.fill: parent
        anchors.margins: Theme.edge - 12
        anchors.topMargin: page.listTop
        visible: page.songsShown
        model: servers.tracks
        name: qsTr("Songs on the server")
        onChosen: index => servers.playTracks(index)
        onMenuAsked: (index, over) => {
            const row = index
            offer([{ text: qsTr("Play from here"), act: () => servers.playTracks(row) },
                   { text: qsTr("Play next"), act: () => servers.queueTracks(row, true) },
                   { text: qsTr("Add to the queue"), act: () => servers.queueTracks(row, false) }], over)
        }
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }
        delegate: Rectangle {
            id: songRow
            required property string title
            required property string artist
            required property string album
            required property int number
            required property double seconds
            required property string kind
            required property int index
            width: songList.width
            height: 40
            color: songOver.hovered ? Theme.raised : "transparent"
            Accessible.role: Accessible.ListItem
            Accessible.name: [songRow.title, songRow.artist].concat(page.view === "search" ? [songRow.album] : []).concat(songRow.seconds > 0 ? [library.timeText(songRow.seconds)] : []).join(", ")
            Accessible.focusable: true
            Accessible.selected: ListView.isCurrentItem
            Accessible.onPressAction: servers.playTracks(songRow.index)
            Ring { shown: songRow.ListView.isCurrentItem && songList.keysHere }
            TapHandler { acceptedButtons: Qt.RightButton; onTapped: songList.rightClickedAt(songRow.index, songRow) }
            Label2 {
                id: songNumber
                x: 12
                width: 30
                anchors.verticalCenter: parent.verticalCenter
                horizontalAlignment: Text.AlignRight
                text: page.view === "album" && songRow.number > 0 ? songRow.number : ""
            }
            Text {
                id: songTitle
                anchors.left: songNumber.right
                anchors.leftMargin: 16
                anchors.verticalCenter: parent.verticalCenter
                width: Math.min(implicitWidth, (parent.width - 460) / 2)
                text: songRow.title
                textFormat: Text.PlainText
                color: Theme.paper
                font.pixelSize: Theme.normal + 1
                elide: Text.ElideRight
            }
            Text {
                anchors.left: songTitle.right
                anchors.leftMargin: 14
                anchors.right: songWords.left
                anchors.rightMargin: 14
                anchors.verticalCenter: parent.verticalCenter
                text: songRow.artist + (page.view === "search" && songRow.album.length > 0 ? "  ·  " + songRow.album : "")
                textFormat: Text.PlainText
                color: Theme.dim
                font.pixelSize: Theme.normal
                elide: Text.ElideRight
            }
            // keys: Enter, the list's
            MouseArea { anchors.fill: parent; onClicked: songList.clickedAt(songRow.index); onDoubleClicked: servers.playTracks(songRow.index) }
            Row {
                id: songWords
                anchors.right: parent.right
                anchors.rightMargin: 18
                anchors.verticalCenter: parent.verticalCenter
                spacing: 16
                Repeater {
                    model: [{ word: qsTr("next"), what: 1 }, { word: qsTr("+ queue"), what: 2 }]
                    Label2 {
                        required property var modelData
                        visible: songOver.hovered
                        text: modelData.word
                        caps: true
                        color: songWordArea.containsMouse ? Theme.signal : Theme.dim
                        // keys: the row's menu
                        MouseArea {
                            id: songWordArea
                            anchors.fill: parent
                            anchors.margins: -6
                            hoverEnabled: true
                            onClicked: servers.queueTracks(songRow.index, modelData.what === 1)
                        }
                    }
                }
                Label2 { width: 50; text: songRow.kind; color: Theme.faint }
                Label2 {
                    width: 60
                    horizontalAlignment: Text.AlignRight
                    text: songRow.seconds > 0 ? library.timeText(songRow.seconds) : ""
                }
            }
            HoverHandler { id: songOver }
        }
    }
}
