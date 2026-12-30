// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Dialogs

// Stations of internet radio: those kept, to play; a new one by its name and address; the
// stations of a station file; or stations looked for in radio-browser.info's directory (only
// when the listener searches). Nothing else goes on the network until a station is played.
// Names and addresses are anybody's words: shown as plain text, never as markup.
Item {
    id: page
    readonly property string heading: qsTr("Radio")
    property bool finding: false
    // A kept station is forgotten at the second asking (its address may have come from the
    // directory or a file no longer at hand, and its hours go with it): the station asked about
    // once, for six seconds. The second press of a double click is no answer (SureButton.qml);
    // the menu's entry, which has to be looked for again, is one (`read`).
    property var forgetting: 0
    Timer { id: forgetLapse; running: page.forgetting !== 0; interval: 6000; onTriggered: page.forgetting = 0 }
    Timer { id: forgetUnread; interval: Math.max(700, Qt.styleHints.mouseDoubleClickInterval + 100) }
    function forget(stationId, read) {
        if (page.forgetting !== stationId || (forgetUnread.running && !read)) {
            page.forgetting = stationId
            forgetUnread.restart()
            forgetLapse.restart()
            return
        }
        page.forgetting = 0
        library.removeStation(stationId)
    }
    // Opens the directory, and looks for the words if any are given.
    function find(words) {
        finding = true
        if (words.length > 0) {
            looked.text = words
            stationFinder.search(words, false)
        }
        looked.take()
    }

    FileDialog {
        id: importer
        title: qsTr("A station file")
        nameFilters: [qsTr("Station files (*.pls *.m3u *.m3u8 *.xspf)"), qsTr("All files (*)")]
        onAccepted: library.importStations(selectedFile)
    }
    function keep() {
        if (address.text.trim().length === 0) return
        if (library.addStation(name.text, address.text)) {
            name.text = ""
            address.text = ""
        }
    }
    function playNow() {
        if (address.text.trim().length === 0) return
        playback.playStation(address.text.trim(), name.text.trim())
    }

    Row {
        id: views
        x: Theme.edge
        y: 16
        spacing: 8
        TextButton { choice: true; text: qsTr("Kept stations"); lit: !page.finding; onClicked: page.finding = false }
        TextButton { choice: true; text: qsTr("Find in the directory"); lit: page.finding; onClicked: page.find("") }
    }
    // In as many lines as the window asks for: the lists below begin under them.
    Flow {
        id: tools
        x: Theme.edge
        y: 62
        width: parent.width - 2 * Theme.edge
        spacing: 8
        visible: !page.finding
        Field {
            id: name
            least: 220
            hint: qsTr("Its name")
            onAccepted: address.take()
        }
        Field {
            id: address
            least: 380
            hint: qsTr("Its address: https://...")
            onAccepted: page.keep()
        }
        TextButton { text: qsTr("Keep"); onClicked: page.keep() }
        TextButton { text: qsTr("Play"); onClicked: page.playNow() }
        TextButton { text: qsTr("Take in a station file"); onClicked: importer.open() }
    }
    Label2 {
        // In the middle, but never over the buttons, which take a second line in a small window.
        anchors.horizontalCenter: parent.horizontalCenter
        y: Math.max(tools.y + tools.height + 20, (parent.height - height) / 2)
        width: parent.width - 80
        visible: !page.finding && library.stations.count === 0
        horizontalAlignment: Text.AlignHCenter
        wrapMode: Text.Wrap
        text: qsTr("No stations yet.\nGive a station's name and the address of its stream (stations show it as a link to listen with, or hand it out as a .pls or .m3u file),\nor take in such a file, or find one in the directory.\nFor radio, Arietta goes on the network only while a station plays, and when you search the directory.")
        font.pixelSize: Theme.normal + 2
        lineHeight: 1.4
    }
    // From the keyboard (KeyedList.qml): Enter plays a station, the menu key offers the rest.
    KeyedList {
        id: list
        anchors.fill: parent
        anchors.margins: Theme.edge - 12
        anchors.topMargin: tools.y + tools.height + 16
        visible: !page.finding
        model: library.stations
        name: qsTr("Stations")
        onChosen: index => playback.playStation(currentItem.url, currentItem.name)
        onMenuAsked: (index, over) => {
            const url = over.url, name = over.name, id = over.stationId
            offer([{ text: qsTr("Play"), act: () => playback.playStation(url, name) },
                   { text: qsTr("Play next"), act: () => playback.queueStation(url, name, true) },
                   { text: qsTr("Add to the queue"), act: () => playback.queueStation(url, name, false) },
                   { text: page.forgetting === id ? qsTr("Really forget it?") : qsTr("Forget the station"), act: () => page.forget(id, true) }], over)
        }
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }
        delegate: Rectangle {
            id: row
            required property var stationId
            required property string name
            required property string url
            required property string genre
            required property int plays
            readonly property bool playingNow: playback.live && playback.playing && playback.albumTitle === row.name
            required property int index
            width: list.width
            height: 44
            color: over.hovered ? Theme.raised : "transparent"
            Accessible.role: Accessible.ListItem
            Accessible.name: [row.name].concat(row.genre.length > 0 ? [row.genre] : []).concat(row.playingNow ? [qsTr("playing")] : []).join(", ")
            Accessible.focusable: true
            Accessible.selected: ListView.isCurrentItem
            Accessible.onPressAction: playback.playStation(row.url, row.name)
            Ring { shown: row.ListView.isCurrentItem && list.keysHere }
            TapHandler { acceptedButtons: Qt.RightButton; onTapped: list.rightClickedAt(row.index, row) }
            Text {
                id: title
                x: 12
                anchors.verticalCenter: parent.verticalCenter
                width: Math.min(implicitWidth, parent.width - 560)
                text: row.name
                textFormat: Text.PlainText
                color: row.playingNow ? Theme.signal : Theme.paper
                font.pixelSize: Theme.normal + 1
                elide: Text.ElideRight
            }
            Label2 {
                anchors.left: title.right
                anchors.leftMargin: 14
                anchors.right: words.left
                anchors.rightMargin: 14
                anchors.verticalCenter: parent.verticalCenter
                text: row.url
                textFormat: Text.PlainText
                color: Theme.faint
                elide: Text.ElideRight
            }
            // keys: Enter, the list's
            MouseArea { anchors.fill: parent; onClicked: list.clickedAt(row.index); onDoubleClicked: playback.playStation(row.url, row.name) }
            Row {
                id: words
                anchors.right: parent.right
                anchors.rightMargin: 18
                anchors.verticalCenter: parent.verticalCenter
                spacing: 16
                Repeater {
                    model: [{ word: qsTr("play"), what: 0 }, { word: qsTr("next"), what: 1 }, { word: qsTr("+ queue"), what: 2 }, { word: qsTr("forget"), what: 3 }]
                    Label2 {
                        required property var modelData
                        readonly property bool asked: modelData.what === 3 && page.forgetting === row.stationId
                        visible: over.hovered || asked
                        text: asked ? qsTr("really forget?") : modelData.word
                        caps: true
                        color: wordArea.containsMouse || asked ? Theme.signal : Theme.dim
                        // keys: the row's menu
                        MouseArea {
                            id: wordArea
                            anchors.fill: parent
                            anchors.margins: -6
                            hoverEnabled: true
                            onClicked: {
                                if (modelData.what === 0) playback.playStation(row.url, row.name)
                                else if (modelData.what === 3) page.forget(row.stationId)
                                else playback.queueStation(row.url, row.name, modelData.what === 1)
                            }
                        }
                    }
                }
                Label2 {
                    width: 110
                    horizontalAlignment: Text.AlignRight
                    text: row.plays === 0 ? "" : qsTr("heard %n time(s)", "", row.plays)
                }
            }
            HoverHandler { id: over }
        }
    }

    // --- The directory ------------------------------------------------------------------------
    Flow {
        id: finder
        x: Theme.edge
        y: 62
        width: parent.width - 2 * Theme.edge
        spacing: 8
        visible: page.finding
        property bool byGenre: false
        Field {
            id: looked
            least: 380
            hint: finder.byGenre ? qsTr("A genre: jazz, classical, news...") : qsTr("Words of its name")
            clearable: true
            onAccepted: stationFinder.search(text, finder.byGenre)
        }
        TextButton { choice: true; text: qsTr("by name"); lit: !finder.byGenre; onClicked: { finder.byGenre = false; if (looked.text.trim().length > 0) stationFinder.search(looked.text, false) } }
        TextButton { choice: true; text: qsTr("by genre"); lit: finder.byGenre; onClicked: { finder.byGenre = true; if (looked.text.trim().length > 0) stationFinder.search(looked.text, true) } }
        TextButton { text: qsTr("Look"); onClicked: stationFinder.search(looked.text, finder.byGenre) }
    }
    Label2 {
        id: foundSaid
        x: Theme.edge
        y: finder.y + finder.height + 8
        width: parent.width - 52
        visible: page.finding
        text: stationFinder.said
        textFormat: Text.PlainText
        color: stationFinder.failed ? Theme.signal : Theme.dim
    }
    Label2 {
        anchors.horizontalCenter: parent.horizontalCenter
        y: Math.max(finder.y + finder.height + 36, (parent.height - height) / 2)
        width: parent.width - 80
        visible: page.finding && stationFinder.found.count === 0 && !stationFinder.busy && stationFinder.said.length === 0
        horizontalAlignment: Text.AlignHCenter
        wrapMode: Text.Wrap
        text: qsTr("Stations from radio-browser.info, a free directory that anybody can add stations to.\nWhat you type here is sent to it when you look, and nothing else; playing a station found here tells the directory it was played, for its counts of what is liked.")
        font.pixelSize: Theme.normal + 2
        lineHeight: 1.4
    }
    KeyedList {
        id: foundList
        anchors.fill: parent
        anchors.margins: Theme.edge - 12
        anchors.topMargin: finder.y + finder.height + 36
        visible: page.finding
        model: stationFinder.found
        name: qsTr("Stations found")
        onChosen: index => stationFinder.play(index)
        onMenuAsked: (index, over) => {
            // (Another search may have been answered while the menu was open: the station it was opened on, or none.)
            const key = model.value(index, "key")
            const its = deed => () => {
                const at = model.value(index, "key") === key ? index : model.values("key").indexOf(key)
                if (at >= 0) deed(at)
            }
            const deeds = [{ text: qsTr("Play"), act: its(at => stationFinder.play(at)) },
                           { text: qsTr("Play next"), act: its(at => stationFinder.queue(at, true)) },
                           { text: qsTr("Add to the queue"), act: its(at => stationFinder.queue(at, false)) }]
            if (!over.kept) deeds.push({ text: qsTr("Keep the station"), act: its(at => stationFinder.keep(at)) })
            offer(deeds, over)
        }
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }
        delegate: Rectangle {
            id: hit
            required property int index
            required property string name
            required property string url
            required property string genre
            required property string country
            required property string codec
            required property int kbps
            required property bool kept
            width: foundList.width
            height: 44
            color: hitOver.hovered ? Theme.raised : "transparent"
            Accessible.role: Accessible.ListItem
            Accessible.name: [hit.name, hit.genre, hit.country, hit.codec + (hit.kbps > 0 ? " " + hit.kbps + qsTr(" kbit/s") : "")].filter(w => w.trim().length > 0)
                             .concat(hit.kept ? [qsTr("kept")] : []).join(", ")
            Accessible.focusable: true
            Accessible.selected: ListView.isCurrentItem
            Accessible.onPressAction: stationFinder.play(hit.index)
            Ring { shown: hit.ListView.isCurrentItem && foundList.keysHere }
            TapHandler { acceptedButtons: Qt.RightButton; onTapped: foundList.rightClickedAt(hit.index, hit) }
            Text {
                id: hitName
                x: 12
                anchors.verticalCenter: parent.verticalCenter
                width: Math.min(implicitWidth, parent.width - 640)
                text: hit.name
                textFormat: Text.PlainText
                color: Theme.paper
                font.pixelSize: Theme.normal + 1
                elide: Text.ElideRight
            }
            Label2 {
                anchors.left: hitName.right
                anchors.leftMargin: 14
                anchors.right: hitWords.left
                anchors.rightMargin: 14
                anchors.verticalCenter: parent.verticalCenter
                text: [hit.genre, hit.country, hit.codec + (hit.kbps > 0 ? " " + hit.kbps + qsTr(" kbit/s") : "")].filter(w => w.trim().length > 0).join("  \u00b7  ")
                textFormat: Text.PlainText
                color: Theme.faint
            }
            // keys: Enter, the list's
            MouseArea { anchors.fill: parent; onClicked: foundList.clickedAt(hit.index); onDoubleClicked: stationFinder.play(hit.index) }
            Row {
                id: hitWords
                anchors.right: parent.right
                anchors.rightMargin: 18
                anchors.verticalCenter: parent.verticalCenter
                spacing: 16
                Repeater {
                    model: [{ word: qsTr("play"), what: 0 }, { word: qsTr("next"), what: 1 }, { word: qsTr("+ queue"), what: 2 }, { word: qsTr("keep"), what: 3 }]
                    Label2 {
                        required property var modelData
                        visible: hitOver.hovered && !(modelData.what === 3 && hit.kept)
                        text: modelData.word
                        caps: true
                        color: hitArea.containsMouse ? Theme.signal : Theme.dim
                        // keys: the row's menu
                        MouseArea {
                            id: hitArea
                            anchors.fill: parent
                            anchors.margins: -6
                            hoverEnabled: true
                            onClicked: {
                                if (modelData.what === 0) stationFinder.play(hit.index)
                                else if (modelData.what === 3) stationFinder.keep(hit.index)
                                else stationFinder.queue(hit.index, modelData.what === 1)
                            }
                        }
                    }
                }
                Label2 {
                    width: 60
                    horizontalAlignment: Text.AlignRight
                    text: hit.kept ? qsTr("kept") : ""
                    caps: true
                    color: Theme.dim
                }
            }
            HoverHandler { id: hitOver }
        }
    }
}
