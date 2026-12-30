// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts

// What was listened to: how long, what most, and when, for the last week, the last month, the
// last year or everything. From the record the library keeps of what is heard (it stays in
// the library's file on this computer); the listener can have none kept, and forget what is.
Item {
    id: page
    signal albumOpened(var albumId)
    signal artistOpened(var personId)
    readonly property string heading: qsTr("Listening")
    RowMenu { id: heardMenu }

    property int period: playback.setting("listeningPeriod", 1)
    property var numbers: ({})
    property bool forgetAsked: false
    property bool kept: playback.setting("history", true)

    function reload() { numbers = library.listening(period) }
    Component.onCompleted: reload()
    onPeriodChanged: {
        playback.setSetting("listeningPeriod", period)
        reload()
    }
    Connections {
        target: library
        function onListeningChanged() { page.reload() }
    }
    readonly property bool nothing: (numbers.seconds ?? 0) <= 0
    readonly property var periodWords: [qsTr("the last seven days"), qsTr("the last thirty days"), qsTr("the last twelve months"), qsTr("all the time there is a record of")]

    // Bars side by side, as high as their share of the highest. What the pointer is over is said in `said`.
    component Bars: Item {
        id: chart
        property var values: []
        property var labels: []
        property var texts: []
        property int every: 1          // a label under every so many bars
        property string said: ""
        property string name                   // what the bars are of, for a screen reader
        implicitHeight: 150
        readonly property real most: Math.max(1e-9, ...values)
        // A screen reader gets the figures of all the bars at once (the pointer gets them one by one).
        Accessible.role: Accessible.Chart
        Accessible.name: name
        Accessible.description: texts.filter(t => (t ?? "").length > 0).join("; ")
        Row {
            id: row
            anchors.fill: parent
            anchors.bottomMargin: 20
            spacing: chart.values.length > 40 ? 1 : chart.values.length > 14 ? 3 : 8
            Repeater {
                model: chart.values.length
                Item {
                    id: bar
                    required property int index
                    width: Math.max(1, (row.width - row.spacing * (chart.values.length - 1)) / Math.max(1, chart.values.length))
                    height: row.height
                    Rectangle {
                        anchors.bottom: parent.bottom
                        width: parent.width
                        height: chart.values[bar.index] > 0 ? Math.max(2, parent.height * chart.values[bar.index] / chart.most) : 1
                        color: over.containsMouse ? Theme.paper : chart.values[bar.index] > 0 ? Theme.dim : Theme.line
                    }
                    Label2 {
                        anchors.top: parent.bottom
                        anchors.topMargin: 5
                        anchors.horizontalCenter: parent.horizontalCenter
                        visible: bar.index % chart.every === 0
                        text: chart.labels[bar.index] ?? ""
                        color: Theme.faint
                    }
                    // keys: none needed; a screen reader is given every bar's figure (the chart's description)
                    MouseArea {
                        id: over
                        anchors.fill: parent
                        anchors.bottomMargin: -20
                        hoverEnabled: true
                        onContainsMouseChanged: chart.said = containsMouse ? (chart.texts[bar.index] ?? "") : ""
                    }
                }
            }
        }
    }

    // A list of what was heard most: a name, who it is by, and how much; a line behind each shows its share of the first.
    component Most: ColumnLayout {
        id: most
        property string title
        property var rows: []
        signal chosen(var row)
        spacing: 2
        Label2 { text: most.title; caps: true; color: Theme.signal; Layout.bottomMargin: 6 }
        Label2 { visible: most.rows.length === 0; text: qsTr("Nothing yet") }
        Repeater {
            model: most.rows
            Rectangle {
                id: line
                required property var modelData
                required property int index
                Layout.fillWidth: true
                implicitHeight: 34
                color: lineArea.containsMouse && lineArea.enabled ? Theme.raised : "transparent"
                Rectangle {
                    anchors.left: parent.left
                    anchors.bottom: parent.bottom
                    height: 2
                    width: parent.width * line.modelData.seconds / Math.max(1e-9, most.rows[0].seconds, line.modelData.seconds)
                    color: Theme.line
                }
                Label2 {
                    id: place
                    x: 6
                    width: 20
                    anchors.verticalCenter: parent.verticalCenter
                    text: line.index + 1
                    color: Theme.faint
                }
                Text {
                    textFormat: Text.PlainText
                    anchors.left: place.right
                    anchors.right: amount.left
                    anchors.rightMargin: 12
                    anchors.verticalCenter: parent.verticalCenter
                    text: line.modelData.name + (line.modelData.by.length > 0 ? "   ·   " + line.modelData.by : "")
                    color: Theme.paper
                    font.pixelSize: Theme.normal
                    elide: Text.ElideRight
                }
                Label2 {
                    id: amount
                    anchors.right: parent.right
                    anchors.rightMargin: 8
                    anchors.verticalCenter: parent.verticalCenter
                    text: line.modelData.text
                }
                Press {
                    id: lineArea
                    enabled: line.modelData.id > 0
                    role: line.modelData.id > 0 ? Accessible.Button : Accessible.StaticText
                    name: (line.index + 1) + ". " + line.modelData.name + (line.modelData.by.length > 0 ? ", " + line.modelData.by : "") + ", " + line.modelData.text
                    cursorShape: enabled ? Qt.PointingHandCursor : Qt.ArrowCursor
                    onActivated: most.chosen(line.modelData)
                }
            }
        }
    }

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
            width: Math.min(flick.width - 14, 1180)
            spacing: 10

            Flow {
                Layout.fillWidth: true
                spacing: 8
                Repeater {
                    model: [qsTr("7 days"), qsTr("30 days"), qsTr("12 months"), qsTr("Everything")]
                    TextButton {
                        choice: true
                        required property string modelData
                        required property int index
                        text: modelData
                        lit: page.period === index
                        onClicked: page.period = index
                    }
                }
            }

            // Nothing in this time, or nothing at all yet.
            Label2 {
                Layout.topMargin: 16
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                visible: page.nothing
                text: (page.numbers.sinceText ?? "").length > 0 ? qsTr("Nothing was listened to in %1.").arg(page.periodWords[page.period])
                      : page.kept ? qsTr("What you listen to from now on is noted here: how long, what, and when.") : qsTr("No record is kept of what you listen to (see below).")
            }

            // The time, and what it was made of.
            RowLayout {
                Layout.topMargin: 14
                visible: !page.nothing
                spacing: 28
                ColumnLayout {
                    spacing: 0
                    Text {
                        textFormat: Text.PlainText
                        text: page.numbers.timeText ?? ""
                        color: Theme.paper
                        font.family: Theme.face
                        font.pixelSize: Theme.huge
                    }
                    Label2 { text: qsTr("of music in %1").arg(page.periodWords[page.period]) }
                }
                ColumnLayout {
                    spacing: 4
                    Layout.alignment: Qt.AlignBottom
                    Label2 {
                        color: Theme.paper
                        text: qsTr("%n track(s) played", "", page.numbers.plays ?? 0) + "  ·  " + qsTr("%n album(s)", "", page.numbers.albums ?? 0)
                              + "  ·  " + qsTr("%n artist(s)", "", page.numbers.artists ?? 0)
                    }
                    Label2 {
                        text: qsTr("on %n day(s)", "", page.numbers.days ?? 0) + ((page.numbers.perDayText ?? "").length > 0 ? "  ·  " + qsTr("%1 a day on average").arg(page.numbers.perDayText) : "")
                    }
                }
            }

            // Day by day, or month by month.
            RowLayout {
                Layout.topMargin: 18
                visible: !page.nothing
                Label2 { text: page.numbers.barsBy === "months" ? qsTr("Month by month") : qsTr("Day by day"); caps: true; color: Theme.signal }
                Item { Layout.fillWidth: true }
                Label2 { text: days.said; color: Theme.paper }
            }
            Bars {
                id: days
                Layout.fillWidth: true
                visible: !page.nothing
                values: (page.numbers.bars ?? []).map(b => b.seconds)
                labels: (page.numbers.bars ?? []).map(b => b.label)
                texts: (page.numbers.bars ?? []).map(b => b.long + ": " + (b.text.length > 0 ? b.text : qsTr("nothing")))
                every: values.length > 45 ? 0x7fffffff : values.length > 14 ? 5 : 1
            }

            // What kind of music it was, by time.
            ColumnLayout {
                Layout.fillWidth: true
                Layout.topMargin: 14
                visible: !page.nothing
                spacing: 6
                Label2 { text: qsTr("What it was"); caps: true; color: Theme.signal }
                Row {
                    Layout.fillWidth: true
                    height: 6
                    spacing: 2
                    Rectangle { height: 6; width: parent.width * (page.numbers.dsdShare ?? 0); color: Theme.paper; visible: width > 0 }
                    Rectangle { height: 6; width: parent.width * (page.numbers.losslessShare ?? 0); color: Theme.dim; visible: width > 0 }
                    Rectangle { height: 6; width: parent.width * (page.numbers.lossyShare ?? 0); color: Theme.faint; visible: width > 0 }
                }
                Label2 {
                    function share(x) { return x > 0 && x < 0.01 ? qsTr("under 1 %") : qsTr("%1 %").arg(Math.round(x * 100)) }
                    text: qsTr("DSD %1  ·  PCM without loss %2  ·  with loss (MP3 and the like) %3").arg(share(page.numbers.dsdShare ?? 0)).arg(share(page.numbers.losslessShare ?? 0)).arg(share(page.numbers.lossyShare ?? 0))
                }
            }

            // What most.
            GridLayout {
                Layout.fillWidth: true
                Layout.topMargin: 22
                visible: !page.nothing
                columns: all.width > 820 ? 2 : 1
                columnSpacing: 40
                rowSpacing: 26
                Most {
                    Layout.fillWidth: true
                    Layout.alignment: Qt.AlignTop
                    Layout.preferredWidth: 1
                    title: qsTr("Artists, by time")
                    rows: page.numbers.artistList ?? []
                    onChosen: row => page.artistOpened(row.id)
                }
                Most {
                    Layout.fillWidth: true
                    Layout.alignment: Qt.AlignTop
                    Layout.preferredWidth: 1
                    title: qsTr("Albums, by time")
                    rows: page.numbers.albumList ?? []
                    onChosen: row => page.albumOpened(row.id)
                }
                Most {
                    Layout.fillWidth: true
                    Layout.alignment: Qt.AlignTop
                    Layout.preferredWidth: 1
                    title: qsTr("Tracks, by how often")
                    rows: page.numbers.trackList ?? []
                    onChosen: row => {
                        const album = library.albumOfTrack(row.id)
                        if (album > 0) page.albumOpened(album)
                    }
                }
                Most {
                    Layout.fillWidth: true
                    Layout.alignment: Qt.AlignTop
                    Layout.preferredWidth: 1
                    title: qsTr("Genres, by time")
                    rows: page.numbers.genreList ?? []
                    onChosen: row => ApplicationWindow.window.related("genre", row.name)
                }
            }

            // When.
            GridLayout {
                Layout.fillWidth: true
                Layout.topMargin: 22
                visible: !page.nothing
                columns: all.width > 820 ? 2 : 1
                columnSpacing: 40
                rowSpacing: 26
                ColumnLayout {
                    Layout.fillWidth: true
                    Layout.preferredWidth: 3
                    RowLayout {
                        Label2 { text: qsTr("By the hour of the day"); caps: true; color: Theme.signal }
                        Item { Layout.fillWidth: true }
                        Label2 { text: hours.said; color: Theme.paper }
                    }
                    Bars {
                        id: hours
                        Layout.fillWidth: true
                        implicitHeight: 110
                        values: page.numbers.hours ?? []
                        labels: values.map((v, i) => String(i))
                        texts: values.map((v, i) => qsTr("%1 to %2 o'clock: %3").arg(i).arg(i + 1).arg(library.lengthText(v)))
                        every: 3
                    }
                }
                ColumnLayout {
                    Layout.fillWidth: true
                    Layout.preferredWidth: 2
                    RowLayout {
                        Label2 { text: qsTr("By the day of the week"); caps: true; color: Theme.signal }
                        Item { Layout.fillWidth: true }
                        Label2 { text: week.said; color: Theme.paper }
                    }
                    Bars {
                        id: week
                        Layout.fillWidth: true
                        implicitHeight: 110
                        values: page.numbers.weekdays ?? []
                        labels: [qsTr("Mon"), qsTr("Tue"), qsTr("Wed"), qsTr("Thu"), qsTr("Fri"), qsTr("Sat"), qsTr("Sun")]
                        texts: values.map((v, i) => [qsTr("Mondays"), qsTr("Tuesdays"), qsTr("Wednesdays"), qsTr("Thursdays"), qsTr("Fridays"), qsTr("Saturdays"), qsTr("Sundays")][i] + ": " + library.lengthText(v))
                    }
                }
            }

            // The latest, whatever the time chosen above.
            Label2 { Layout.topMargin: 26; visible: (page.numbers.recent ?? []).length > 0; text: qsTr("Lately"); caps: true; color: Theme.signal }
            Repeater {
                model: page.numbers.recent ?? []
                Rectangle {
                    id: heard
                    required property var modelData
                    Layout.fillWidth: true
                    implicitHeight: 32
                    color: heardArea.containsMouse && heardArea.enabled ? Theme.raised : "transparent"
                    Label2 {
                        id: when
                        x: 6
                        width: 130
                        anchors.verticalCenter: parent.verticalCenter
                        text: heard.modelData.when
                    }
                    Text {
                        textFormat: Text.PlainText
                        anchors.left: when.right
                        anchors.right: part.left
                        anchors.rightMargin: 12
                        anchors.verticalCenter: parent.verticalCenter
                        text: heard.modelData.title + (heard.modelData.artist.length > 0 ? "   ·   " + heard.modelData.artist : "") + (heard.modelData.album.length > 0 ? "   ·   " + heard.modelData.album : "")
                        color: heard.modelData.counted ? Theme.paper : Theme.dim
                        font.pixelSize: Theme.normal
                        elide: Text.ElideRight
                    }
                    Label2 {
                        id: part
                        anchors.right: parent.right
                        anchors.rightMargin: 8
                        anchors.verticalCenter: parent.verticalCenter
                        text: heard.modelData.text
                    }
                    // A song played before is played again by a click, as in other players' histories;
                    // its album and the queue are in its menu. One no longer in the library opens its
                    // album where that is still known.
                    Press {
                        id: heardArea
                        readonly property bool playable: heard.modelData.trackId > 0 && heard.modelData.there
                        enabled: playable || heard.modelData.albumId > 0
                        role: enabled ? Accessible.Button : Accessible.StaticText
                        name: [heard.modelData.when, heard.modelData.title, heard.modelData.artist, heard.modelData.album].filter(w => (w ?? "").length > 0).join(", ")
                        description: playable ? qsTr("Plays it; its menu opens the album or adds it to the queue") : qsTr("Opens its album")
                        tip: playable ? qsTr("Play it") : ""
                        offersMenu: playable
                        onActivated: playable ? playback.playTracks([heard.modelData.trackId], 0) : page.albumOpened(heard.modelData.albumId)
                        onMenuAsked: heardMenu.offer([
                            { text: qsTr("Play"), act: () => playback.playTracks([heard.modelData.trackId], 0) },
                            { text: qsTr("Play next"), act: () => playback.queueTracks([heard.modelData.trackId], true) },
                            { text: qsTr("Add to the queue"), act: () => playback.queueTracks([heard.modelData.trackId], false) },
                            { text: qsTr("Open the album"), enabled: heard.modelData.albumId > 0, act: () => page.albumOpened(heard.modelData.albumId) }], heard)
                    }
                }
            }

            // The library, and the record itself.
            Label2 {
                Layout.topMargin: 26
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                visible: (page.numbers.all ?? 0) > 0
                text: qsTr("%1 of the library's %n track(s) have been played at least once.", "", page.numbers.all ?? 0).arg(page.numbers.played ?? 0)
            }
            Label2 {
                Layout.fillWidth: true
                Layout.maximumWidth: 860
                wrapMode: Text.Wrap
                readonly property bool since: (page.numbers.sinceText ?? "").length > 0
                text: (page.kept ? (since ? qsTr("A record is kept of what you listen to, since %1: what, when and for how long.").arg(page.numbers.sinceText)
                                          : qsTr("A record is kept of what you listen to: what, when and for how long."))
                                 : (since ? qsTr("No record is kept of what you listen to; what is shown is from before.") : qsTr("No record is kept of what you listen to.")))
                      + (page.kept || since ? " " + qsTr("The record is in Arietta's library on this computer and goes nowhere else.") : "")
            }
            Label2 {
                readonly property var services: (listenbrainz.on ? ["ListenBrainz"] : []).concat(lastfm.on ? ["Last.fm"] : [])
                visible: services.length > 0
                Layout.fillWidth: true
                Layout.maximumWidth: 860
                wrapMode: Text.Wrap
                text: qsTr("Whatever is kept here, what you listen to is also sent to the service you connected: %1.").arg(services.join(", "))
            }
            Flow {
                Layout.fillWidth: true
                spacing: 8
                Layout.bottomMargin: 12
                TextButton {
                    text: page.kept ? qsTr("Keep no record") : qsTr("Keep a record")
                    onClicked: {
                        page.kept = !page.kept
                        playback.setSetting("history", page.kept)
                    }
                }
                TextButton {
                    text: qsTr("Forget what was listened to")
                    visible: !page.forgetAsked && (page.numbers.sinceText ?? "").length > 0
                    onClicked: {
                        page.forgetAsked = true
                        ApplicationWindow.window.changedUnderTheClick()      // ("Forget it" comes in this place)
                    }
                }
                RowWord { visible: page.forgetAsked; text: qsTr("All of it, for good?"); color: Theme.signal }
                TextButton {
                    text: qsTr("Forget it")
                    strong: true
                    visible: page.forgetAsked
                    onClicked: {
                        page.forgetAsked = false
                        library.forgetListening()
                    }
                }
                TextButton { text: qsTr("No"); visible: page.forgetAsked; onClicked: page.forgetAsked = false }
            }
        }
    }
}
