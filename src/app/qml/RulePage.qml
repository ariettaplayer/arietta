// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts

// A playlist that keeps itself: its rule, written and tried out. What the rule finds is shown
// underneath while it is typed; where the text stops being a rule, that is said.
Item {
    id: page
    property var playlistId: 0         // 0: a new one
    property string playlistName
    property string startRule
    readonly property string heading: playlistId ? playlistName : qsTr("A playlist that keeps itself")
    readonly property var examples: [
        { word: qsTr("Rated four or more"), rule: "rating >= 4 order by rating down" },
        { word: qsTr("Liked, not heard for a month"), rule: "rating >= 3.5 and not played in 30 days" },
        { word: qsTr("Never played"), rule: "unplayed" },
        { word: qsTr("New this month"), rule: "added in 30 days order by added down" },
        { word: qsTr("Most played"), rule: "played order by plays down limit 50" },
        { word: qsTr("Two hours at random"), rule: "order by random limit 2 hours" },
        { word: "DSD", rule: "dsd" },
        { word: qsTr("High resolution"), rule: "dsd or (lossless and rate >= 88.2)" },
        { word: qsTr("Not rated yet"), rule: "unrated and played" }
    ]
    property var result: ({ ok: true, tracks: 0, duration: "" })
    signal kept(var playlistId)
    // What is written and not kept is asked about before the page is left (Main.qml's leaving):
    // a rule changed, or for a new playlist anything typed. (`done`: kept, and the page goes.)
    property bool done: false
    readonly property bool unkept: !done && (page.playlistId ? rule.text.trim() !== page.startRule.trim()
                                                             : rule.text.trim().length > 0 || name.text.trim().length > 0)
    readonly property string unkeptWhat: page.playlistId ? qsTr("The rule was changed.") : qsTr("The playlist has not been made yet.")

    function look() { result = library.tryRule(rule.text, true, page.playlistId) }
    // False where it cannot be kept (what is written is no rule, or a new playlist has no name):
    // the page says why, and stays.
    function keep() {
        if (!result.ok) {
            rule.forceActiveFocus()
            return false
        }
        if (page.playlistId) {
            if (!library.setPlaylistRule(page.playlistId, rule.text)) return false
            page.done = true
            page.kept(page.playlistId)
            return true
        }
        if (name.text.trim().length === 0) {
            name.take()
            return false
        }
        const made = library.newSmartPlaylist(name.text, rule.text)
        if (!made) return false
        page.done = true
        page.kept(made)
        return true
    }
    function asItWas() {
        rule.text = page.startRule
        name.text = ""
        look()
    }
    Component.onCompleted: {
        rule.text = startRule
        look()
        if (!playlistId) name.take()
        else rule.forceActiveFocus()
    }
    Timer { id: soon; interval: 250; onTriggered: page.look() }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: Theme.edge
        anchors.topMargin: 16
        spacing: 10

        Flow {
            Layout.fillWidth: true
            spacing: 8
            Field {
                id: name
                visible: !page.playlistId
                least: 320
                hint: qsTr("Its name")
                onAccepted: rule.forceActiveFocus()
            }
            TextButton {
                text: page.playlistId ? qsTr("Keep this rule") : qsTr("Make it")
                strong: true
                enabledNow: page.result.ok && (page.playlistId || name.text.trim().length > 0)
                onClicked: page.keep()
            }
            RowWord {
                leftPadding: 12
                visible: page.result.ok
                text: page.result.ok ? qsTr("finds %n track(s)", "", page.result.tracks) + (page.result.tracks > 0 ? "  ·  " + page.result.duration : "") : ""
                color: page.result.tracks > 0 ? Theme.paper : Theme.dim
            }
        }

        // The rule itself.
        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: Math.max(64, rule.contentHeight + 22)
            color: Theme.panel
            border.color: rule.activeFocus ? Theme.signal : Theme.line
            HoverHandler { cursorShape: Qt.IBeamCursor }
            TapHandler { onTapped: rule.forceActiveFocus() }
            TextEdit {
                textFormat: TextEdit.PlainText
                id: rule
                Accessible.name: qsTr("The rule")
                // Tab goes on to the next control (a rule or a report has no use for a tab character).
                activeFocusOnTab: true
                Keys.onTabPressed: event => { nextItemInFocusChain(true).forceActiveFocus(Qt.TabFocusReason); event.accepted = true }
                Keys.onBacktabPressed: event => { nextItemInFocusChain(false).forceActiveFocus(Qt.BacktabFocusReason); event.accepted = true }
                anchors.fill: parent
                anchors.margins: 11
                color: Theme.paper
                selectionColor: Theme.signal
                selectedTextColor: Theme.night
                font.pixelSize: Theme.normal + 1
                wrapMode: TextEdit.Wrap
                selectByMouse: true
                onTextChanged: soon.restart()
                Keys.onPressed: event => ruleEdit.keys(event)
                EditMenu { id: ruleEdit }
                // Enter keeps the rule; it is one line of thought, however long.
                Keys.onReturnPressed: page.keep()
                Keys.onEnterPressed: page.keep()
                Label2 {
                    visible: rule.text.length === 0
                    text: qsTr("everything (type a rule, or choose one below to begin with)")
                    font.pixelSize: Theme.normal
                    color: Theme.faint
                }
            }
        }
        // Where the text stops being a rule, and why.
        Text {
            Layout.fillWidth: true
            visible: !page.result.ok
            wrapMode: Text.Wrap
            textFormat: Text.StyledText
            color: Theme.dim
            font.pixelSize: Theme.normal
            text: {
                if (page.result.ok) return ""
                const clean = s => s.replace(/&/g, "&amp;").replace(/</g, "&lt;")
                const at = Math.min(page.result.at ?? 0, rule.text.length)
                const rest = rule.text.slice(at)
                return clean(rule.text.slice(0, at)) + "<font color=\"" + Theme.signal + "\"><u>" + (rest.length > 0 ? clean(rest) : qsTr("(here)")) + "</u></font>"
                       + "<br><font color=\"" + Theme.signal + "\">" + clean(page.result.error ?? "") + "</font>"
            }
        }

        Flow {
            Layout.fillWidth: true
            spacing: 8
            Repeater {
                model: page.examples
                TextButton {
                    choice: true
                    required property var modelData
                    text: modelData.word
                    lit: rule.text === modelData.rule
                    onClicked: {
                        rule.text = modelData.rule
                        page.look()
                    }
                }
            }
        }
        Label2 {
            Layout.fillWidth: true
            wrapMode: Text.Wrap
            lineHeight: 1.25
            // (The words of the rule language itself stay English: rules are read in it, whatever the window's language.)
            text: qsTr("A rule is conditions joined with and, or, not and brackets. Words: rated, unrated, played, unplayed, lossless, lossy, dsd, pcm, stereo, multichannel. "
                       + "Texts (title, artist, albumartist, album, composer, genre, format, path) with is, has, starts, ends: genre is jazz, artist has \"miles davis\". "
                       + "Numbers (year, rating, plays, length, rate, bits) with = < > <= >=: year < 1970, length > 10:00. "
                       + "Times (added, played): added in 2 weeks, played before 2026, not played in 90 days. "
                       + "Then, if wanted: order by year down, title · order by random · limit 50 · limit 2 hours.")
        }

        TrackList {
            Layout.fillWidth: true
            Layout.fillHeight: true
            withAlbum: true
            model: library.ruleTracks
            onPlayed: row => {
                const ids = []
                for (let i = 0; i < library.ruleTracks.count; ++i) ids.push(library.ruleTracks.value(i, "trackId"))
                playback.playTracks(ids, row)
            }
            onQueued: (trackId, next) => playback.queueTrack(trackId, next)
            onListed: trackId => ApplicationWindow.window.choosePlaylist([trackId], 0, false)
        }
    }
}
