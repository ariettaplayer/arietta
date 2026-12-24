// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls.Basic

// The choices above a list of the library: words to look for, the kind of audio, channels,
// genre, decade, and the order. They are kept between starts (except the words) and while
// other pages are looked at. What the list shows can be kept as a playlist that keeps itself.
Column {
    id: bar
    property string which: "albums"            // or "tracks"
    property var sorts: []                     // [{ value, text, down }]: `down` is the way it runs when chosen
    property string count                      // what the list holds, in words
    property bool offersList: false            // the albums can be shown as tiles or as lines
    property var plays: []                     // buttons that play what the list shows: [{ text, how }]
    signal played(int how)
    readonly property var view: which === "albums" ? library.albumsView : library.tracksView
    property var made: library.browseChoices()
    Connections {
        target: library
        function onContentChanged() { bar.made = library.browseChoices() }
    }
    readonly property bool narrowed: (view.kind ?? "") !== "" || (view.channels ?? "") !== "" || (view.genre ?? "") !== ""
                                     || (view.decade ?? 0) !== 0 || (view.words ?? "").trim() !== ""
    function set(changes) {
        const v = Object.assign({}, bar.view, changes)
        if (which === "albums") library.albumsView = v
        else library.tracksView = v
        const kept = Object.assign({}, v)
        delete kept.words
        playback.setSetting(which === "albums" ? "albumsView" : "tracksView", kept)
    }
    function clear() {
        words.text = ""
        set({ kind: "", channels: "", genre: "", decade: 0, words: "" })
    }
    // A heading of the list was clicked: sort by it, or the other way round if it is so already.
    function sortBy(key) {
        if ((view.sort ?? sorts[0].value) === key) set({ down: !(view.down ?? false) })
        else {
            const o = sorts.find(s => s.value === key)
            set({ sort: key, down: o ? o.down === true : false })
        }
    }
    // What was chosen before, when the page is first made; the tracks are read only then.
    Component.onCompleted: {
        const kept = playback.setting(which === "albums" ? "albumsView" : "tracksView", {})
        if (which === "albums") library.albumsView = kept
        else {
            library.tracksView = kept
            library.lookAtTracks()
        }
    }

    spacing: 8

    Flow {
        width: bar.width
        spacing: 8
        Field {
            id: words
            width: 156
            hint: bar.which === "albums" ? qsTr("Filter albums") : qsTr("Filter tracks")
            clearable: true
            text: bar.view.words ?? ""
            onTextChanged: soon.restart()
            Timer {
                id: soon
                interval: 250
                onTriggered: if ((bar.view.words ?? "") !== words.text) bar.set({ words: words.text })
            }
        }
        TextButton {
            choice: true
            text: qsTr("Filters")
            lit: bar.expanded
            onClicked: bar.expanded = !bar.expanded
        }
        // The order, and which way it runs (or, at random, another draw).
        Choice {
            id: order
            name: qsTr("Order")
            lights: false
            value: bar.view.sort ?? bar.sorts[0].value
            options: bar.sorts
            onChosen: value => {
                const o = bar.sorts.find(s => s.value === value)
                bar.set({ sort: value, down: o ? o.down === true : false })
            }
        }
        Rectangle {
            visible: {
                const sort = bar.view.sort ?? bar.sorts[0].value
                return sort !== "" && sort !== "random"
            }
            width: 34
            height: 34
            color: wayArea.containsMouse ? Theme.raised : "transparent"
            border.color: Theme.line
            Chevron {
                anchors.centerIn: parent
                up: !(bar.view.down ?? false)
                color: Theme.paper
            }
            Press {
                id: wayArea
                name: qsTr("Turn the order round")
                description: (bar.view.down ?? false) ? qsTr("highest first") : qsTr("lowest first")
                onActivated: bar.set({ down: !(bar.view.down ?? false) })
            }
        }
        TextButton {
            visible: bar.which === "albums" && (bar.view.sort ?? "") === "random"
            text: qsTr("Again")
            onClicked: library.shuffleAlbums()
        }
        Row {
            visible: bar.offersList
            TextButton { choice: true; text: qsTr("Tiles"); lit: !(bar.view.list ?? false); onClicked: bar.set({ list: false }) }
            TextButton { choice: true; text: qsTr("List"); lit: bar.view.list ?? false; onClicked: bar.set({ list: true }) }
        }
        Item { width: 8; height: 34; visible: bar.offersList }
        TextButton {
            visible: bar.plays.length > 0
            text: bar.plays[0]?.text ?? ""
            onClicked: bar.played(bar.plays[0].how)
        }
        TextButton {
            visible: bar.plays.length > 1
            id: shuffleButton
            name: qsTr("Shuffle")
            text: qsTr("Shuffle") + " ▾"
            onClicked: randomMenu.offer(bar.plays.slice(1).map(p => ({ text: p.text, act: () => bar.played(p.how) })), shuffleButton)
            RowMenu { id: randomMenu; ofButton: true }
        }
        Item { width: 8; height: 34; visible: bar.plays.length > 0 }
        Label2 {
            height: 34
            verticalAlignment: Text.AlignVCenter
            text: bar.count
            color: bar.narrowed ? Theme.paper : Theme.dim
        }
    }
    property bool expanded: false
    Flow {
        width: bar.width
        visible: bar.expanded
        spacing: 8
        Choice {
            name: qsTr("Kind")
            id: kindChoice
            value: bar.view.kind ?? ""
            options: {
                const o = [{ value: "", text: qsTr("All kinds") }, { value: "dsd", text: "DSD" }, { value: "hires", text: qsTr("Hi-res PCM"), note: qsTr("above 16 bits or 48 kHz") },
                           { value: "cd", text: qsTr("CD quality"), note: qsTr("16 bits, 44.1 or 48 kHz") }, { value: "lossless", text: qsTr("Lossless") }, { value: "lossy", text: qsTr("Lossy") }]
                for (const f of bar.made.formats ?? []) o.push({ value: "format:" + f.name, text: f.name, note: qsTr("%n track(s)", "", f.tracks) })
                return o
            }
            onChosen: value => bar.set({ kind: value })
        }
        Choice {
            name: qsTr("Channels")
            id: channelsChoice
            value: bar.view.channels ?? ""
            options: [{ value: "", text: qsTr("Any channels") }, { value: "stereo", text: qsTr("Stereo") }, { value: "multichannel", text: qsTr("Multichannel") }]
            onChosen: value => bar.set({ channels: value })
        }
        Choice {
            name: qsTr("Genre")
            visible: (bar.made.genres ?? []).length > 0
            id: genreChoice
            value: bar.view.genre ?? ""
            options: [{ value: "", text: qsTr("All genres") }].concat((bar.made.genres ?? []).map(g => ({ value: g, text: g })))
            onChosen: value => bar.set({ genre: value })
        }
        Choice {
            name: qsTr("Decade")
            visible: (bar.made.decades ?? []).length > 1
            id: decadeChoice
            value: bar.view.decade ?? 0
            options: [{ value: 0, text: qsTr("Any decade") }].concat((bar.made.decades ?? []).map(d => ({ value: d, text: qsTr("%1s", "a decade: 1970s").arg(d) })))
            onChosen: value => bar.set({ decade: value })
        }
    }
    Flow {
        width: bar.width
        spacing: 8
        Repeater {
            model: [kindChoice, channelsChoice, genreChoice, decadeChoice]
            TextButton {
                required property var modelData
                required property int index
                visible: modelData.value !== modelData.options[0].value
                choice: true
                lit: true
                readonly property string label: modelData.at ? modelData.options[modelData.at].text : String(modelData.value)
                text: (label.length > 26 ? label.slice(0, 25) + "…" : label) + "  ×"
                name: qsTr("Remove filter %1").arg(label)
                onClicked: {
                    const change = {}
                    change[["kind", "channels", "genre", "decade"][index]] = modelData.options[0].value
                    bar.set(change)
                }
            }
        }
        TextButton {
            visible: bar.narrowed
            text: qsTr("Show all")
            onClicked: bar.clear()
        }
        TextButton {
            visible: bar.narrowed || (bar.which === "tracks" && (bar.view.sort ?? "") !== "")
            text: qsTr("Keep as a playlist")
            onClicked: ApplicationWindow.window.openRule(0, "", library.viewRule(bar.which))
        }
    }
}
