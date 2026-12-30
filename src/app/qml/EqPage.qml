// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Dialogs
import QtQuick.Layouts

// The equaliser's profile in use: its curve, and its filters to change. A filter is moved by
// dragging its mark in the picture or by typing its numbers; every change is kept at once.
Item {
    id: page
    readonly property string heading: playback.eqName.length > 0 ? qsTr("Equaliser") + "  ·  " + playback.eqName : qsTr("Equaliser")
    // Asked by the window before this page is left (Main.qml: `leaving`).
    readonly property bool unkept: playback.eqUnkept
    readonly property string unkeptWhat: qsTr("The equaliser \u201c%1\u201d was changed.").arg(playback.eqName)
    function keep() { playback.keepEq() }
    function asItWas() { playback.revertEq() }
    // How many dB the picture shows above and below the line: enough for what the filters do.
    property real span: 12

    function xOf(hz) { return plot.width * Math.log(Math.max(20, Math.min(20000, hz)) / 20) / Math.log(1000) }
    function hzAt(x) { return 20 * Math.pow(1000, Math.max(0, Math.min(1, x / plot.width))) }
    function yOf(db) { return plot.height / 2 - Math.max(-span, Math.min(span, db)) / span * plot.height / 2 }
    function dbAt(y) { return (plot.height / 2 - y) / (plot.height / 2) * span }
    // Numbers in the window's way (44,1 in German: Qt.locale() is the language in use), without
    // separators of thousands, so that what is shown can be typed back and read by number().
    function hzText(hz) { return hz >= 100 || Math.round(hz * 10) % 10 === 0 ? Math.round(hz).toString() : (Math.round(hz * 10) / 10).toLocaleString(Qt.locale(), "f", 1) }
    function dbText(db) { return (db > 0 ? "+" : "") + (Math.round(db * 10) / 10).toLocaleString(Qt.locale(), "f", 1) }
    function qText(q) { return (Math.round(q * 100) / 100).toLocaleString(Qt.locale(), "f", 2) }
    // What is typed, as a number (NaN: it is none, and the old value stays), with its unit or without.
    function number(text) {
        const plain = text.trim().replace("\u2212", "-").replace(/\s*(hz|db)$/i, "")
        return /^[+-]?(\d+([.,]\d*)?|[.,]\d+)$/.test(plain) ? Number(plain.replace(",", ".")) : NaN
    }
    // A frequency: "10k" and "1.5 kHz" are thousands, and so is a point or comma before three digits ("12,000").
    function hertz(text) {
        const plain = text.trim().replace(/\s*hz$/i, ""), thousands = plain.replace(/\s*k$/i, "")
        if (thousands !== plain) return number(thousands) * 1000
        if (/^\d{1,2}[.,]\d{3}$/.test(plain)) return Number(plain.replace(/[.,]/, ""))
        return number(plain)
    }
    // The kinds of filter in the window's language (the words Playback has them by are its own).
    readonly property var kindWords: ({ "bell": qsTr("bell"), "low shelf": qsTr("low shelf"), "high shelf": qsTr("high shelf"), "high-pass": qsTr("high-pass"),
                                        "low-pass": qsTr("low-pass"), "notch": qsTr("notch"), "band-pass": qsTr("band-pass"), "all-pass": qsTr("all-pass") })
    // A frequency under the pointer, to three digits: nobody means 1037.4 Hz.
    function tidy(hz) {
        const step = Math.pow(10, Math.floor(Math.log(hz) / Math.LN10) - 2)
        return Math.round(hz / step) * step
    }
    function fit() {
        let most = 6
        const curve = playback.eqCurve(120)
        for (let i = 0; i < curve.length; ++i) most = Math.max(most, Math.abs(curve[i]))
        for (let i = 0; i < playback.eqBands.count; ++i) most = Math.max(most, Math.abs(playback.eqBands.value(i, "gain")))
        span = most <= 11 ? 12 : most <= 17 ? 18 : 24
    }
    Component.onCompleted: fit()

    // No profile in use (switched off, or another output's settings came with it): the ways to
    // one are here, not only under Settings. This page was a dead end that said so and nothing more.
    FileDialog {
        id: chooser
        title: qsTr("An equaliser's profile")
        nameFilters: [qsTr("Profiles (*.txt)"), qsTr("All files (*)")]
        onAccepted: playback.importEq(selectedFile)
    }
    ColumnLayout {
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        anchors.margins: Theme.edge
        spacing: 12
        visible: playback.eqName.length === 0
        Label2 {
            text: qsTr("No profile is in use")
            font.pixelSize: Theme.large
            font.weight: Font.Light
        }
        Label2 {
            Layout.fillWidth: true
            Layout.maximumWidth: 860
            wrapMode: Text.Wrap
            text: playback.eqProfiles.length > 0
                  ? qsTr("Choose one of yours, load one from a file, or make one of your own. A profile is a text file as Equalizer APO and the AutoEq project write them (for headphones: the file called ParametricEQ.txt).")
                  : qsTr("Load one from a file, or make one of your own. A profile is a text file as Equalizer APO and the AutoEq project write them (for headphones: the file called ParametricEQ.txt).")
        }
        Flow {
            Layout.fillWidth: true
            Layout.topMargin: 6
            spacing: 8
            visible: playback.eqProfiles.length > 0
            Repeater {
                model: playback.eqProfiles
                TextButton {
                    required property string modelData
                    text: modelData
                    onClicked: playback.chooseEq(modelData)
                }
            }
        }
        RowLayout {
            Layout.topMargin: 6
            spacing: 8
            TextButton { text: qsTr("Load a profile"); onClicked: chooser.open() }
            TextButton { text: qsTr("Make a new one"); onClicked: playback.newEq(ApplicationWindow.window.freeEqName()) }
        }
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: Theme.edge
        spacing: 10
        visible: playback.eqName.length > 0

        // The picture: frequency from left to right (20 Hz to 20 kHz), louder upwards.
        Item {
            id: plot
            Layout.fillWidth: true
            Layout.preferredHeight: Math.max(180, Math.min(300, page.height * 0.42))
            Layout.leftMargin: 34
            Layout.rightMargin: 8
            Layout.bottomMargin: 18

            Canvas {
                id: canvas
                anchors.fill: parent
                onPaint: {
                    const ctx = getContext("2d")
                    ctx.reset()
                    ctx.lineWidth = 1
                    for (const hz of [20, 50, 100, 200, 500, 1000, 2000, 5000, 10000, 20000]) {
                        const x = Math.round(page.xOf(hz)) + 0.5
                        ctx.strokeStyle = Theme.line
                        ctx.beginPath()
                        ctx.moveTo(x, 0)
                        ctx.lineTo(x, height)
                        ctx.stroke()
                    }
                    for (let db = -page.span; db <= page.span; db += 6) {
                        const y = Math.round(page.yOf(db)) + 0.5
                        ctx.strokeStyle = db === 0 ? Theme.faint : Theme.line
                        ctx.beginPath()
                        ctx.moveTo(0, y)
                        ctx.lineTo(width, y)
                        ctx.stroke()
                    }
                    const count = Math.max(2, Math.floor(width / 2))
                    const curve = playback.eqCurve(count)
                    ctx.strokeStyle = Theme.signal
                    ctx.lineWidth = 2
                    ctx.beginPath()
                    for (let i = 0; i < curve.length; ++i) {
                        const x = i / (curve.length - 1) * width, y = page.yOf(curve[i])
                        if (i === 0) ctx.moveTo(x, y)
                        else ctx.lineTo(x, y)
                    }
                    ctx.stroke()
                }
                onWidthChanged: requestPaint()
                onHeightChanged: requestPaint()
                Connections {
                    target: playback
                    function onEqEdited() {
                        page.fit()
                        canvas.requestPaint()
                    }
                }
                Connections {
                    target: page
                    function onSpanChanged() { canvas.requestPaint() }
                }
                // Another profile (chosen, loaded or made on this page).
                Connections {
                    target: playback
                    function onEqChanged() {
                        page.fit()
                        canvas.requestPaint()
                    }
                }
            }
            // The scales.
            Repeater {
                model: [{ hz: 20, word: "20" }, { hz: 50, word: "50" }, { hz: 100, word: "100" }, { hz: 200, word: "200" }, { hz: 500, word: "500" }, { hz: 1000, word: "1k" },
                        { hz: 2000, word: "2k" }, { hz: 5000, word: "5k" }, { hz: 10000, word: "10k" }, { hz: 20000, word: "20k" }]
                Label2 {
                    required property var modelData
                    x: page.xOf(modelData.hz) - width / 2
                    y: plot.height + 4
                    text: modelData.word
                    color: Theme.faint
                }
            }
            Repeater {
                model: [-1, 0, 1]
                Label2 {
                    required property int modelData
                    x: -width - 8
                    y: page.yOf(modelData * page.span) - height / 2
                    text: (modelData > 0 ? "+" : "") + modelData * page.span
                    color: Theme.faint
                }
            }
            // A mark for every filter, where it is. Dragged: sideways its frequency, up and down
            // its gain; the wheel over it makes it wider or narrower.
            Repeater {
                model: playback.eqBands
                Rectangle {
                    id: mark
                    required property int index
                    required property string kind
                    required property double hz
                    required property double gain
                    required property double q
                    required property bool hasGain
                    width: 12
                    height: 12
                    color: grip.pressed || grip.containsMouse ? Theme.paper : Theme.night
                    border.color: grip.pressed || grip.containsMouse ? Theme.paper : Theme.signal
                    border.width: 2
                    Binding {
                        target: mark
                        property: "x"
                        value: page.xOf(mark.hz) - 6
                        when: !grip.drag.active
                    }
                    Binding {
                        target: mark
                        property: "y"
                        value: page.yOf(mark.hasGain ? mark.gain : 0) - 6
                        when: !grip.drag.active
                    }
                    Label2 {
                        anchors.bottom: parent.top
                        anchors.bottomMargin: 3
                        anchors.horizontalCenter: parent.horizontalCenter
                        visible: grip.pressed || grip.containsMouse
                        text: page.hzText(mark.hz) + " Hz" + (mark.hasGain ? "  " + page.dbText(mark.gain) + " dB" : "") + "  Q " + page.qText(mark.q)
                        color: Theme.paper
                    }
                    // keys: each filter's numbers in the list below (typed, then Enter)
                    MouseArea {
                        id: grip
                        anchors.fill: parent
                        anchors.margins: -6
                        hoverEnabled: true
                        cursorShape: Qt.SizeAllCursor
                        drag.target: mark
                        drag.threshold: 2
                        drag.minimumX: -6
                        drag.maximumX: plot.width - 6
                        drag.minimumY: mark.hasGain ? -6 : plot.height / 2 - 6
                        drag.maximumY: mark.hasGain ? plot.height - 6 : plot.height / 2 - 6
                        onPositionChanged: {
                            if (drag.active) playback.setEqBand(mark.index, mark.kind, page.tidy(page.hzAt(mark.x + 6)), Math.round(page.dbAt(mark.y + 6) * 10) / 10, mark.q, false)
                        }
                        onReleased: playback.hearEq()
                        onWheel: wheel => {
                            playback.setEqBand(mark.index, mark.kind, mark.hz, mark.gain, mark.q * (wheel.angleDelta.y > 0 ? 1.1 : 1 / 1.1), false)
                            soon.restart()
                        }
                    }
                }
            }
            // The wheel turns in steps: what it set is heard once it rests.
            Timer {
                id: soon
                interval: 500
                onTriggered: playback.hearEq()
            }
        }

        // What was changed is heard and not written down: that is the listener's to say.
        RowLayout {
            Layout.fillWidth: true
            spacing: 8
            visible: playback.eqUnkept
            Label2 {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                color: Theme.signal
                text: qsTr("Changed. You hear it as it is now; the profile itself is as it was until you keep the changes.")
            }
            TextButton { text: qsTr("Keep"); strong: true; onClicked: playback.keepEq() }
            TextButton { text: qsTr("As it was"); onClicked: playback.revertEq() }
        }

        // What is said of the filters, the filters as numbers, and what else can be done: in one place that
        // scrolls, since the curve leaves little room under it in a small window (and the keys are followed
        // there: Main.qml, showFocused).
        Flickable {
            id: rows
            Layout.fillWidth: true
            Layout.fillHeight: true
            contentHeight: below.implicitHeight
            clip: true
            boundsBehavior: Flickable.StopAtBounds
            ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }
            ColumnLayout {
                id: below
                width: rows.width - 12
                spacing: 6
                Label2 {
                    Layout.fillWidth: true
                    Layout.bottomMargin: 4
                    wrapMode: Text.Wrap
                    text: (playback.eqLowered > 0.05 ? qsTr("Played %1 dB lower, so that what the curve raises cannot clip.").arg(playback.eqLowered.toLocaleString(Qt.locale(), "f", 1)) : qsTr("The curve raises nothing, so nothing is played lower."))
                          + " " + qsTr("Drag a mark to move its filter; the wheel over a mark makes it wider or narrower. Or type a number and press Enter. A change is heard at once, with a short gap in the music.")
                }
                Repeater {
                    model: playback.eqBands
                    RowLayout {
                        id: row
                        required property int index
                        required property string kind
                        required property double hz
                        required property double gain
                        required property double q
                        required property bool hasGain
                        Layout.fillWidth: true
                        spacing: 8
                        onHzChanged: hzField.text = page.hzText(hz)
                        onGainChanged: gainField.text = page.dbText(gain)
                        onQChanged: qField.text = page.qText(q)

                        Label2 {
                            Layout.preferredWidth: 22
                            text: row.index + 1
                            horizontalAlignment: Text.AlignRight
                            font.pixelSize: Theme.normal
                        }
                        TextButton {
                            Layout.preferredWidth: 120
                            text: page.kindWords[row.kind] ?? row.kind
                            name: qsTr("Filter %1: %2").arg(row.index + 1).arg(text)
                            onClicked: playback.setEqBand(row.index, playback.nextEqKind(row.kind), row.hz, row.gain, row.q)
                        }
                        Field {
                            id: hzField
                            Layout.preferredWidth: 90
                            hint: "Hz"
                            name: qsTr("Filter %1, frequency in Hz").arg(row.index + 1)
                            Component.onCompleted: text = page.hzText(row.hz)
                            // (All three: at Enter or with the keys gone elsewhere. A number left in a field
                            // without Enter stayed shown while the filter kept its old value. Nothing changed:
                            // nothing is heard anew, Playback::hearEq. Left as it is shown, the filter keeps what it
                            // is, which may have more digits than are shown.)
                            onEditingFinished: {
                                const v = page.hertz(text)
                                if (text !== page.hzText(row.hz) && !isNaN(v) && v > 0) playback.setEqBand(row.index, row.kind, v, row.gain, row.q)
                                text = page.hzText(row.hz)
                            }
                        }
                        Label2 { text: "Hz" }
                        Field {
                            id: gainField
                            Layout.preferredWidth: 80
                            opacity: row.hasGain ? 1 : 0.3
                            enabled: row.hasGain
                            hint: "dB"
                            name: qsTr("Filter %1, level in dB").arg(row.index + 1)
                            Component.onCompleted: text = page.dbText(row.gain)
                            onEditingFinished: {
                                const v = page.number(text)
                                if (text !== page.dbText(row.gain) && !isNaN(v)) playback.setEqBand(row.index, row.kind, row.hz, v, row.q)
                                text = page.dbText(row.gain)
                            }
                        }
                        Label2 { text: "dB"; opacity: row.hasGain ? 1 : 0.3 }
                        Field {
                            id: qField
                            Layout.preferredWidth: 80
                            hint: "Q"
                            name: qsTr("Filter %1, Q").arg(row.index + 1)
                            Component.onCompleted: text = page.qText(row.q)
                            onEditingFinished: {
                                const v = page.number(text)
                                if (text !== page.qText(row.q) && !isNaN(v) && v > 0) playback.setEqBand(row.index, row.kind, row.hz, row.gain, v)
                                text = page.qText(row.q)
                            }
                        }
                        Label2 { text: rows.width > 780 ? qsTr("Q (higher: narrower)") : "Q" }
                        Item { Layout.fillWidth: true }
                        TextButton {
                            text: qsTr("Take out")
                            name: qsTr("Take out filter %1").arg(row.index + 1)
                            enabledNow: playback.eqBands.count > 1
                            onClicked: playback.removeEqBand(row.index)
                        }
                    }
                }
                Flow {
                    Layout.fillWidth: true
                    Layout.topMargin: 6
                    spacing: 8
                    TextButton { text: qsTr("Add a filter"); onClicked: playback.addEqBand() }
                    Item { width: 12; height: 1 }
                    Field {
                        hint: qsTr("Keep a copy under another name")
                        onAccepted: {
                            if (text.trim().length > 0) playback.copyEq(playback.eqName, text)
                            text = ""
                        }
                    }
                    RowWord { text: playback.eqUnkept ? qsTr("the changes go into the copy, and this one stays as it was") : qsTr("to try changes on the copy and keep this one as it is") }
                }
            }
        }
    }
}
