// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts

// Every track of the library as a table: narrowed by the choices above it, sorted by any of
// its columns. A double click plays the list from that track; the album's name opens it. The
// columns shown are the listener's (the headings' menu: a right click, the menu key or
// Shift+F10 on a heading), kept in the view's choices as `columns`; the title is always there.
BrowsePage {
    id: page
    navigationViews: [table]
    signal albumOpened(var albumId)
    readonly property string heading: qsTr("Tracks")
    readonly property var sorts: [{ value: "", text: qsTr("In album order") }, { value: "title", text: qsTr("By title") }, { value: "artist", text: qsTr("By artist") },
                                  { value: "album", text: qsTr("By album") }, { value: "year", text: qsTr("By year") }, { value: "length", text: qsTr("By length"), down: true },
                                  { value: "format", text: qsTr("By kind") }, { value: "rating", text: qsTr("By rating"), down: true },
                                  { value: "plays", text: qsTr("By times played"), down: true }, { value: "played", text: qsTr("By last played"), down: true },
                                  { value: "added", text: qsTr("By date added"), down: true }, { value: "rate", text: qsTr("By sample rate"), down: true },
                                  { value: "bits", text: qsTr("By bit depth"), down: true }, { value: "random", text: qsTr("At random") }]
    readonly property string sortedBy: library.tracksView.sort ?? ""
    readonly property bool down: library.tracksView.down ?? false
    // The columns there can be, in their order; the title stands first and always.
    readonly property var allColumns: [{ key: "artist", text: qsTr("Artist") }, { key: "album", text: qsTr("Album") }, { key: "year", text: qsTr("Year") },
                                       { key: "length", text: qsTr("Time") }, { key: "format", text: qsTr("Kind") },
                                       { key: "rate", text: qsTr("Sample rate"), heading: qsTr("Rate") }, { key: "bits", text: qsTr("Bits") },
                                       { key: "rating", text: qsTr("Rating") }, { key: "plays", text: qsTr("Plays") },
                                       { key: "played", text: qsTr("Last played"), heading: qsTr("Played") }, { key: "added", text: qsTr("Added") }]
    readonly property var columns: library.tracksView.columns ?? ["artist", "album", "year", "length", "format", "rating", "plays", "added"]
    function shows(key) { return columns.indexOf(key) >= 0 }
    function showColumn(key, on) {
        bar.set({ columns: allColumns.map(c => c.key).filter(k => k === key ? on : shows(k)) })
    }
    // So many rows chosen from the second on once the tracks are there (`--page tracks:chosen`).
    property int chooseOnceThere: 0
    function chooseSome() {
        if (chooseOnceThere <= 0 || table.count < 2) return
        table.anchor = 1
        table.chooseRange(1, Math.min(table.count - 1, chooseOnceThere), false)
        chooseOnceThere = 0
    }
    onChooseOnceThereChanged: Qt.callLater(chooseSome)
    Connections {
        target: library.tracks
        function onCountChanged() { Qt.callLater(page.chooseSome) }
    }
    function offerColumns(over) {
        table.offer([{ text: qsTr("Title"), checked: true, enabled: false, act: () => {} }]
                    .concat(allColumns.map(c => ({ text: c.text, checked: page.shows(c.key), act: () => page.showColumn(c.key, !page.shows(c.key)) }))), over)
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 8
        spacing: 6
        BrowseBar {
            id: bar
            Layout.fillWidth: true
            Layout.leftMargin: 12
            Layout.topMargin: 8
            which: "tracks"
            sorts: page.sorts
            count: qsTr("%n track(s)", "", library.tracks.count) + " · " + library.tracksTime
            plays: library.tracks.count > 1 ? [{ text: qsTr("Play all"), how: 0 }, { text: qsTr("Tracks at random"), how: 1 }] : []
            onPlayed: how => playback.playShownTracks(0, how)
        }
        // From the keyboard (KeyedList.qml): Enter plays the list from a track, the menu key offers
        // the rest (its album too), 1 to 5 rate it and 0 takes the rating away (all those chosen,
        // where it is one of them); Tab goes on to the headings, which sort. Several are chosen as
        // KeyedList.qml says.
        KeyedList {
            id: table
            Layout.fillWidth: true
            Layout.fillHeight: true
            visible: library.tracks.count > 0
            model: library.tracks
            name: qsTr("Tracks")
            keyRole: "trackId"
            manyDeeds: () => table.trackDeeds(() => table.chosenValues("trackId"))
            onChosen: index => playback.playShownTracks(index, 0)
            onMenuAsked: (index, over) => {
                const id = over.trackId, album = over.albumId
                const deeds = [{ text: qsTr("Play from here"), act: () => {
                                   const at = table.placeOf(id, index)
                                   if (at >= 0) playback.playShownTracks(at, 0)
                                   else playback.playTracks([id], 0)
                               } },
                               { text: qsTr("Play next"), act: () => playback.queueTrack(id, true) },
                               { text: qsTr("Add to the queue"), act: () => playback.queueTrack(id, false) },
                               { text: qsTr("Add to a playlist…"), act: () => ApplicationWindow.window.choosePlaylist([id], 0, false) }]
                if (album > 0) deeds.push({ text: qsTr("Open the album"), act: () => page.albumOpened(album) })
                const person = ApplicationWindow.window.artistId(over.artist)
                if (person) deeds.push({ text: qsTr("Open the artist"), act: () => ApplicationWindow.window.openArtist(person) })
                offer(deeds.concat(ApplicationWindow.window.noteDeeds(id, over.title), ApplicationWindow.window.trackLinks(id, false)), over)
            }
            onOtherKey: event => {
                if (event.modifiers !== Qt.NoModifier || !currentItem) return
                if (event.key >= Qt.Key_0 && event.key <= Qt.Key_5) {
                    if (many && isChosenAt(currentIndex)) playback.rateTracks(chosenValues("trackId"), (event.key - Qt.Key_0) * 2)
                    else library.rate(currentItem.trackId, (event.key - Qt.Key_0) * 2)
                    event.accepted = true
                }
            }
            clip: true
            boundsBehavior: Flickable.StopAtBounds
            ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }
            // The headings stay in view while the table scrolls.
            headerPositioning: ListView.OverlayHeader

            // A column chosen is left out where the window is too narrow for it.
            readonly property int gap: 14
            readonly property int yearWidth: page.shows("year") && width > 760 ? room("year", 46) : 0
            readonly property int lengthWidth: page.shows("length") ? room("length", 52) : 0
            readonly property int kindWidth: page.shows("format") && width > 980 ? room("format", 104) : 0
            readonly property int rateWidth: page.shows("rate") && width > 760 ? room("rate", 78) : 0
            readonly property int bitsWidth: page.shows("bits") && width > 760 ? room("bits", 36) : 0
            readonly property int ratingWidth: page.shows("rating") ? room("rating", 70) : 0
            readonly property int playsWidth: page.shows("plays") && width > 1180 ? room("plays", 46) : 0
            readonly property int playedWidth: page.shows("played") && width > 980 ? room("played", 86) : 0
            readonly property int addedWidth: page.shows("added") && width > 1180 ? room("added", 86) : 0
            // What stands in the column needs `least`, its heading what the language in use needs.
            function room(key, least) {
                const column = page.allColumns.find(c => c.key === key)
                return Math.max(least, Theme.headingWidth(column.heading ?? column.text))
            }
            readonly property var fixedWidths: [yearWidth, lengthWidth, kindWidth, rateWidth, bitsWidth, ratingWidth, playsWidth, playedWidth, addedWidth]
            readonly property int fixed: fixedWidths.reduce((sum, w) => sum + w, 0)
            readonly property int shownColumns: 1 + page.shows("artist") + page.shows("album") + fixedWidths.filter(w => w > 0).length
            // At the end of each row, room of its own for the row's menu ("…" under the pointer).
            readonly property int moreWidth: 26
            readonly property real rest: width - 24 - fixed - moreWidth - (shownColumns + 1) * gap
            readonly property real shares: 0.38 + (page.shows("artist") ? 0.30 : 0) + (page.shows("album") ? 0.32 : 0)
            readonly property real titleWidth: Math.max(90, rest * 0.38 / shares)
            readonly property real artistWidth: page.shows("artist") ? Math.max(70, rest * 0.30 / shares) : 0
            readonly property real albumWidth: page.shows("album") ? Math.max(70, rest * 0.32 / shares) : 0
            function widthOf(key) {
                return { title: titleWidth, artist: artistWidth, album: albumWidth, year: yearWidth, length: lengthWidth, format: kindWidth, rate: rateWidth,
                         bits: bitsWidth, rating: ratingWidth, plays: playsWidth, played: playedWidth, added: addedWidth }[key] ?? 0
            }
            function rateText(rate) { return rate > 0 ? qsTr("%1 kHz").arg((rate / 1000).toLocaleString(Qt.locale(), "f", rate % 1000 === 0 ? 0 : 1)) : "" }

            header: Rectangle {
                id: headings
                z: 2
                width: table.width
                height: 32
                color: Theme.night
                // The menu of the columns, also from a heading's keys.
                TapHandler { acceptedButtons: Qt.RightButton; onTapped: page.offerColumns(headings) }
                Row {
                    x: 12
                    spacing: table.gap
                    anchors.verticalCenter: parent.verticalCenter
                    Repeater {
                        model: [{ key: "title", heading: qsTr("Title") }].concat(page.allColumns)
                        SortHeading {
                            id: heading
                            required property var modelData
                            width: table.widthOf(modelData.key)
                            visible: width > 0
                            text: modelData.heading ?? modelData.text
                            key: modelData.key
                            atEnd: ["year", "length", "rate", "bits", "plays", "played", "added"].indexOf(modelData.key) >= 0
                            sortedBy: page.sortedBy
                            down: page.down
                            offersMenu: true
                            onAsked: key => bar.sortBy(key)
                            onMenuAsked: page.offerColumns(heading)
                        }
                    }
                }
                Rectangle { anchors.bottom: parent.bottom; width: parent.width; height: 1; color: Theme.line }
            }

            delegate: Rectangle {
                id: line
                required property int index
                required property var trackId
                required property var albumId
                required property string title
                required property string artist
                required property string album
                required property double seconds
                required property string format
                required property int rating
                required property int year
                required property int plays
                required property var played
                required property var added
                required property int rate
                required property int bits
                readonly property bool heard: playback.playing && line.trackId === playback.trackId
                readonly property bool picked: table.isChosen(line.trackId)
                width: table.width
                height: Theme.compact ? 34 : 42
                color: line.picked ? Theme.chosen : over.hovered ? Theme.raised : "transparent"
                Accessible.role: Accessible.ListItem
                Accessible.name: [line.title].concat([line.artist, line.album].filter(s => s.length > 0)).concat(line.year > 0 ? [line.year] : [])
                                 .concat([library.timeText(line.seconds)]).concat(line.rating > 0 ? [qsTr("rated %1 of 5").arg(line.rating / 2)] : [])
                                 .concat(line.heard ? [qsTr("playing")] : []).join(", ")
                Accessible.focusable: true
                Accessible.selectable: true
                Accessible.selected: line.picked
                Accessible.onPressAction: playback.playShownTracks(line.index, 0)
                Behavior on color { ColorAnimation { duration: 90 } }
                Ring { shown: line.ListView.isCurrentItem && table.keysHere }
                HoverHandler { id: over }
                TapHandler { acceptedButtons: Qt.RightButton; onTapped: table.rightClickedAt(line.index, line) }
                Rectangle { visible: line.heard; width: 3; height: parent.height; color: Theme.signal }
                // To play the list from here.
                // keys: Enter, the list's; Shift and Ctrl with the arrows and Space choose
                MouseArea {
                    anchors.fill: parent
                    onClicked: mouse => table.clickedAt(line.index, mouse.modifiers)
                    onDoubleClicked: playback.playShownTracks(line.index, 0)
                }
                Row {
                    x: 12
                    height: parent.height
                    spacing: table.gap
                    Text {
                        textFormat: Text.PlainText
                        anchors.verticalCenter: parent.verticalCenter
                        width: table.titleWidth
                        text: line.title
                        color: line.heard ? Theme.signal : Theme.paper
                        font.pixelSize: Theme.normal
                        elide: Text.ElideRight
                    }
                    ArtistLink {
                        anchors.verticalCenter: parent.verticalCenter
                        visible: width > 0
                        width: table.artistWidth
                        text: line.artist
                        track: line.trackId
                        keyed: false
                        withKeys: held => table.clickedAt(line.index, held)
                        font.pixelSize: Theme.normal
                        elide: Text.ElideRight
                    }
                    Text {
                        textFormat: Text.PlainText
                        anchors.verticalCenter: parent.verticalCenter
                        visible: width > 0
                        width: table.albumWidth
                        text: line.album
                        color: albumArea.containsMouse ? Theme.paper : Theme.dim
                        font.pixelSize: Theme.normal
                        font.underline: albumArea.containsMouse
                        elide: Text.ElideRight
                        // keys: the row's menu ("Open the album")
                        MouseArea {
                            id: albumArea
                            width: Math.min(parent.implicitWidth, parent.width)
                            height: parent.height
                            enabled: line.albumId > 0
                            hoverEnabled: true
                            cursorShape: Qt.PointingHandCursor
                            onClicked: mouse => {
                                if (mouse.modifiers & (Qt.ControlModifier | Qt.ShiftModifier)) table.clickedAt(line.index, mouse.modifiers)
                                else page.albumOpened(line.albumId)
                            }
                        }
                    }
                    Label2 {
                        anchors.verticalCenter: parent.verticalCenter
                        visible: table.yearWidth > 0
                        width: table.yearWidth
                        horizontalAlignment: Text.AlignRight
                        text: line.year > 0 ? line.year : ""
                        color: yearLink.containsMouse ? Theme.signal : Theme.dim
                        font.underline: yearLink.containsMouse
                        Press {
                            id: yearLink
                            keyed: false
                            enabled: line.year > 0
                            withKeys: held => table.clickedAt(line.index, held)
                            onActivated: ApplicationWindow.window.related("year", line.year)
                        }
                        font.pixelSize: Theme.normal
                    }
                    Label2 {
                        anchors.verticalCenter: parent.verticalCenter
                        visible: width > 0
                        width: table.lengthWidth
                        horizontalAlignment: Text.AlignRight
                        text: library.timeText(line.seconds)
                        font.pixelSize: Theme.normal
                    }
                    Label2 {
                        anchors.verticalCenter: parent.verticalCenter
                        visible: table.kindWidth > 0
                        width: table.kindWidth
                        text: line.format
                    }
                    Label2 {
                        anchors.verticalCenter: parent.verticalCenter
                        visible: width > 0
                        width: table.rateWidth
                        horizontalAlignment: Text.AlignRight
                        text: table.rateText(line.rate)
                    }
                    Label2 {
                        anchors.verticalCenter: parent.verticalCenter
                        visible: width > 0
                        width: table.bitsWidth
                        horizontalAlignment: Text.AlignRight
                        text: line.bits > 0 ? line.bits : ""
                        font.pixelSize: Theme.normal
                    }
                    Item {
                        anchors.verticalCenter: parent.verticalCenter
                        visible: width > 0
                        width: table.ratingWidth
                        height: 16
                        Rating {
                            keyed: false
                            Accessible.ignored: true
                            anchors.verticalCenter: parent.verticalCenter
                            opacity: line.rating > 0 || over.hovered ? 1 : 0
                            value: line.rating
                            onRated: value => library.rate(line.trackId, value)
                        }
                    }
                    Label2 {
                        anchors.verticalCenter: parent.verticalCenter
                        visible: table.playsWidth > 0
                        width: table.playsWidth
                        horizontalAlignment: Text.AlignRight
                        text: line.plays > 0 ? line.plays : ""
                        font.pixelSize: Theme.normal
                    }
                    Label2 {
                        anchors.verticalCenter: parent.verticalCenter
                        visible: width > 0
                        width: table.playedWidth
                        horizontalAlignment: Text.AlignRight
                        text: line.played > 0 ? Qt.formatDate(new Date(line.played * 1000), "yyyy-MM-dd") : ""
                    }
                    Label2 {
                        anchors.verticalCenter: parent.verticalCenter
                        visible: table.addedWidth > 0
                        width: table.addedWidth
                        horizontalAlignment: Text.AlignRight
                        text: line.added > 0 ? Qt.formatDate(new Date(line.added * 1000), "yyyy-MM-dd") : ""
                    }
                }
                // Under the pointer, at the row's end in room of its own: the row's menu (play next,
                // to the queue, into a playlist, the album), as a right click gives it. The words
                // "+ playlist, next, + queue" were laid over the row until 2026-12-13: over the last
                // columns they hid the rating's marks, over the end of the names the album's name.
                Item {
                    id: more
                    readonly property bool rowMenu: true
                    visible: over.hovered || moreArea.containsMouse
                    anchors.right: parent.right
                    anchors.rightMargin: 8
                    width: table.moreWidth
                    height: parent.height
                    Row {
                        anchors.centerIn: parent
                        spacing: 3
                        Repeater {
                            model: 3
                            Rectangle { width: 3; height: 3; color: moreArea.containsMouse ? Theme.signal : Theme.dim }
                        }
                    }
                    // keys: the row's menu (the Menu key, or Shift+F10)
                    MouseArea {
                        id: moreArea
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: table.rightClickedAt(line.index, line)
                    }
                }
            }
        }
        Item {
            visible: library.tracks.count === 0
            Layout.fillWidth: true
            Layout.fillHeight: true
            Column {
                anchors.centerIn: parent
                spacing: 14
                Label2 {
                    anchors.horizontalCenter: parent.horizontalCenter
                    text: library.empty ? qsTr("Nothing in the library yet") : qsTr("No track matches these choices")
                    font.pixelSize: Theme.large
                    font.weight: Font.Light
                }
                TextButton {
                    anchors.horizontalCenter: parent.horizontalCenter
                    visible: bar.narrowed
                    text: qsTr("Show all")
                    onClicked: bar.clear()
                }
            }
        }
    }
}
