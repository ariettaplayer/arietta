// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts

// The names of the CD in the drive, typed (Discs::setNames): for a disc MusicBrainz does not know,
// or names wrongly. What is kept is the disc's from then on: its entries in the queue, a rip of it
// and the disc put in again have it.
Item {
    id: page
    readonly property string heading: qsTr("The CD's names")
    readonly property bool ofDisc: true          // in the colour of the disc's picture (Main.qml)
    property var start: discs.names()
    property int changes: 0
    // The disc the names shown are for: another put in (or none) leaves what was typed as it is,
    // and says so; it is never kept as that disc's names.
    property string filledFor: ""
    readonly property bool another: filledFor !== discs.discId
    readonly property bool typed: changes >= 0 && !same()
    readonly property bool unkept: typed && !another
    readonly property bool shown: discs.present || typed
    readonly property string unkeptWhat: qsTr("The CD's names were changed.")

    function collect() {
        const tracks = []
        for (let i = 0; i < rows.count; ++i) {
            const row = rows.itemAt(i)
            tracks.push({ title: row ? row.title : "", artist: row ? row.artist : "" })
        }
        return { title: album.text, artist: albumArtist.text, year: year.text, genre: genre.text, tracks: tracks }
    }
    // (Spaces typed around a name are no change, and neither are those the disc itself has there.)
    function differs(text, was) { return text !== (was ?? "") && text.trim() !== (was ?? "") }
    function same() {
        const now = collect()
        const was = start.tracks ?? []
        if (differs(now.title, start.title) || differs(now.artist, start.artist) || differs(now.year, start.year)
            || differs(now.genre, start.genre) || now.tracks.length !== was.length)
            return false
        for (let i = 0; i < was.length; ++i)
            if (differs(now.tracks[i].title, was[i].title) || differs(now.tracks[i].artist, was[i].artist)) return false
        return true
    }
    function fill() {
        start = discs.names()
        album.text = start.title ?? ""
        albumArtist.text = start.artist ?? ""
        year.text = start.year ?? ""
        genre.text = start.genre ?? ""
        rows.model = (start.tracks ?? []).slice()
        changes = 0
        filledFor = discs.discId
    }
    function keep() {
        if (!page.another && discs.setNames(collect(), filledFor)) fill()
    }
    function asItWas() { fill() }
    Component.onCompleted: fill()
    // The disc read (or another put in, or its names found) while nothing has been typed here.
    Connections {
        target: discs
        function onChanged() { if (!page.typed) page.fill() }
    }

    Flickable {
        id: flick
        anchors.fill: parent
        anchors.margins: Theme.edge
        contentHeight: all.implicitHeight
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        ScrollBar.vertical: ScrollBar {}

        ColumnLayout {
            id: all
            width: flick.width - 14
            spacing: 10

            Label2 {
                visible: !discs.present && !page.typed
                text: qsTr("No CD is in the drive.")
                color: Theme.dim
            }
            // What was typed stays readable when the disc changes, and is not kept for another.
            Label2 {
                visible: page.typed && page.another
                Layout.fillWidth: true
                Layout.maximumWidth: 860
                wrapMode: Text.WordWrap
                color: Theme.signal
                text: discs.present ? qsTr("Another CD is in the drive now: the names typed here were for the disc before, and are not kept for this one.")
                                    : qsTr("The CD was taken out: the names typed here were for it, and are kept only with it in the drive.")
            }
            TextButton {
                visible: page.typed && page.another && discs.present
                text: qsTr("Start with this disc")
                onClicked: page.fill()
            }
            Label2 {
                visible: discs.present
                Layout.fillWidth: true
                Layout.maximumWidth: 860
                wrapMode: Text.WordWrap
                color: Theme.dim
                text: qsTr("For a disc MusicBrainz does not know, or names wrongly. What you keep here is this disc's from now on: its tracks in the queue, a rip of it and the disc put in again have it. A track without an artist of its own is the album's.")
            }

            GridLayout {
                visible: page.shown
                Layout.topMargin: 6
                columns: 4
                columnSpacing: 12
                rowSpacing: 10
                Label2 { text: qsTr("Album") }
                Field { id: album; hint: qsTr("Album"); Layout.columnSpan: 3; Layout.fillWidth: true; Layout.maximumWidth: 720; onTextChanged: page.changes += 1 }
                Label2 { text: qsTr("Artist") }
                Field { id: albumArtist; hint: qsTr("Artist"); Layout.columnSpan: 3; Layout.fillWidth: true; Layout.maximumWidth: 720; onTextChanged: page.changes += 1 }
                Label2 { text: qsTr("Year") }
                Field { id: year; hint: qsTr("Year"); Layout.preferredWidth: 140; onTextChanged: page.changes += 1 }
                Label2 { text: qsTr("Genre"); Layout.leftMargin: 12 }
                Field { id: genre; hint: qsTr("Genre"); Layout.fillWidth: true; Layout.maximumWidth: 480; onTextChanged: page.changes += 1 }
            }

            Label2 { visible: page.shown; Layout.topMargin: 10; text: qsTr("Its tracks: title, artist"); caps: true; color: Theme.signal }
            Repeater {
                id: rows
                RowLayout {
                    id: row
                    required property var modelData
                    required property int index
                    property alias title: titleField.text
                    property alias artist: artistField.text
                    visible: page.shown
                    Layout.fillWidth: true
                    Layout.maximumWidth: 1000
                    spacing: 12
                    Label2 {
                        Layout.preferredWidth: 32
                        horizontalAlignment: Text.AlignRight
                        text: row.index + 1
                        color: Theme.dim
                    }
                    Field {
                        id: titleField
                        Layout.fillWidth: true
                        Layout.preferredWidth: 3
                        hint: qsTr("Title of track %1").arg(row.index + 1)
                        text: row.modelData.title ?? ""
                        onTextChanged: page.changes += 1
                    }
                    Field {
                        id: artistField
                        Layout.fillWidth: true
                        Layout.preferredWidth: 2
                        hint: qsTr("Artist of track %1").arg(row.index + 1)
                        text: row.modelData.artist ?? ""
                        onTextChanged: page.changes += 1
                    }
                }
            }

            Flow {
                visible: page.shown
                Layout.fillWidth: true
                Layout.topMargin: 10
                spacing: 10
                TextButton { text: qsTr("Keep"); strong: true; enabledNow: page.unkept && !discs.ripping; onClicked: page.keep() }
                TextButton { text: qsTr("As it was"); enabledNow: page.unkept; onClicked: page.asItWas() }
            }
            Label2 {
                visible: discs.ripping
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
                color: Theme.dim
                text: qsTr("The disc is being ripped with the names it had when the rip began.")
            }
            Item { Layout.preferredHeight: 20 }
        }
    }
}
