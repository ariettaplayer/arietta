// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import QtQuick.Dialogs

// A report about the output in use, to hand to whoever looks into a fault on it: what Arietta,
// the sound system and the driver say of the device, and what the app plays now and how. The
// listener sees all of it before it goes anywhere; nothing is sent from here. Below it, a silent
// check of the same output: digital silence in every format it says it takes, and what really
// happened (the listener starts it; Arietta plays nothing meanwhile); and the bit-perfect
// self-test, which is heard: a pattern played through it and recorded back, said as such before
// it is started.
Item {
    id: page
    readonly property string heading: qsTr("Report about the output in use")
    readonly property bool outputFree: !playback.playing || playback.paused
    // What the self-test records from ("": the sound system's monitor of the output).
    property string capture: ""
    property bool live: false
    readonly property string displayed: live ? playback.eventsText : playback.report
    FileDialog {
        id: save
        title: qsTr("Save report")
        fileMode: FileDialog.SaveFile
        defaultSuffix: "txt"
        nameFilters: [qsTr("Text files (*.txt)")]
        onAccepted: playback.saveReport(selectedFile, page.live)
    }
    Component.onCompleted: {
        playback.makeReport()
        playback.lookForCaptures()
    }
    Connections {
        target: playback
        function onCapturesChanged() {
            const list = playback.captures
            if (!list.some(c => c.value === page.capture)) page.capture = list.length > 0 ? list[0].value : ""
        }
        function onOutputChanged() { playback.lookForCaptures() }
    }

    // What ends a check comes into view as the check begins, wherever the page was scrolled to.
    readonly property bool checking: playback.checking
    onCheckingChanged: if (checking) laidOut.start()
    Timer {
        id: laidOut
        interval: 50
        onTriggered: {
            all.ensurePolished()
            page.ApplicationWindow.window.scrollTo(whole, underWay)
        }
    }

    // A panel of text that can be read, selected and scrolled.
    component TextPanel: Rectangle {
        property alias text: panelText.text
        color: Theme.panel
        border.color: Theme.line
        Flickable {
            id: flick
            anchors.fill: parent
            anchors.margins: 1
            clip: true
            contentWidth: width
            contentHeight: panelText.contentHeight + 22
            onContentHeightChanged: if (page.live && !moving && !panelText.selectedText.length)
                                        contentY = Math.max(0, contentHeight - height)
            boundsBehavior: Flickable.StopAtBounds
            ScrollBar.vertical: ScrollBar {}
            TextEdit {
                textFormat: TextEdit.PlainText
                id: panelText
                Accessible.name: qsTr("The report")
                // Tab goes on to the next control (a rule or a report has no use for a tab character).
                activeFocusOnTab: true
                Keys.onTabPressed: event => { nextItemInFocusChain(true).forceActiveFocus(Qt.TabFocusReason); event.accepted = true }
                Keys.onBacktabPressed: event => { nextItemInFocusChain(false).forceActiveFocus(Qt.BacktabFocusReason); event.accepted = true }
                x: 11
                y: 11
                width: flick.width - 22
                readOnly: true
                selectByMouse: true
                wrapMode: TextEdit.Wrap
                color: Theme.paper
                selectionColor: Theme.signal
                selectedTextColor: Theme.night
                font.family: "monospace"
                font.pixelSize: Theme.small
                Keys.onPressed: event => panelEdit.keys(event)
                EditMenu { id: panelEdit }
            }
        }
    }

    // The page scrolls as a whole where its parts need more than the window has: the results at
    // its end, and the "Stop" of the test that is heard, lay under the player's bar.
    Flickable {
        id: whole
        anchors.fill: parent
        anchors.margins: Theme.edge
        anchors.rightMargin: 10
        contentHeight: all.height
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

        ColumnLayout {
            id: all
            width: whole.width - 14
            height: Math.max(implicitHeight, whole.height)     // (with room to spare the report has it)
            spacing: 12

            Label2 {
                Layout.fillWidth: true
                Layout.maximumWidth: 860
                wrapMode: Text.Wrap
                text: qsTr("What Arietta, the sound system and the driver know about the output in use: the formats and rates it takes, how it is connected, how the system describes it. "
                           + "It names no music and nothing about you or this computer beyond its system and its sound devices. Read it, copy it, and put it into your report of what went wrong, "
                           + "with what you heard and what Arietta said in your own words.")
            }
            // What interrupted the sound on this output, counted since a time it says (Playback::diagnostics).
            ColumnLayout {
                Layout.fillWidth: true
                spacing: 4
                visible: !page.live
                readonly property var d: playback.diagnostics
                Label2 {
                    Layout.fillWidth: true
                    Layout.maximumWidth: 860
                    wrapMode: Text.Wrap
                    color: Theme.paper
                    text: parent.d.any ? qsTr("%1, what interrupted the sound:").arg(parent.d.sinceText) : qsTr("%1, nothing interrupted the sound.").arg(parent.d.sinceText)
                }
                Repeater {
                    model: {
                        const d = parent.d
                        const lines = []
                        if (d.ranDry > 0) lines.push(qsTr("Nothing came to the output in time, %n time(s): %1 s of silence in all.", "", d.ranDry).arg(Number(d.ranDrySeconds).toLocaleString(Qt.locale(), "f", 2)))
                        if (d.underruns > 0) lines.push(qsTr("The device ran dry %n time(s), and its driver brought it back.", "", d.underruns))
                        if (d.carriedOn > 0) lines.push(qsTr("The output failed and was opened again where the music was, %n time(s).", "", d.carriedOn))
                        if (d.failed > 0) lines.push(qsTr("The output failed and playing stopped, %n time(s).", "", d.failed))
                        return lines
                    }
                    Label2 {
                        required property string modelData
                        Layout.fillWidth: true
                        Layout.maximumWidth: 860
                        Layout.leftMargin: 12
                        wrapMode: Text.Wrap
                        color: Theme.paper
                        text: modelData
                    }
                }
                // The latest of them, each with its time.
                Repeater {
                    model: parent.d.lines.slice(0, 5)
                    Label2 {
                        required property string modelData
                        Layout.fillWidth: true
                        Layout.maximumWidth: 860
                        Layout.leftMargin: 12
                        wrapMode: Text.Wrap
                        color: Theme.dim
                        text: modelData
                    }
                }
                TextButton {
                    visible: parent.d.any
                    text: qsTr("Count from now")
                    onClicked: playback.countAgain()
                }
            }
            Flow {
                Layout.fillWidth: true
                spacing: 8
                TextButton {
                    text: page.live ? qsTr("Report") : qsTr("Live events")
                    enabledNow: !playback.checking
                    onClicked: if (enabledNow) page.live = !page.live
                }
                TextButton {
                    id: copyButton
                    strong: true
                    text: qsTr("Copy")
                    enabledNow: (page.live || !playback.reporting) && page.displayed.length > 0
                    onClicked: {
                        if (!enabledNow) return
                        playback.copyReport(page.live)
                        copyButton.said(qsTr("copied"))
                    }
                }
                TextButton {
                    text: qsTr("Save…")
                    enabledNow: copyButton.enabledNow
                    onClicked: if (enabledNow) save.open()
                }
                TextButton {
                    visible: page.live
                    text: qsTr("Clear events")
                    onClicked: playback.clearEvents()
                }
                TextButton {
                    visible: !page.live
                    text: qsTr("Make it again")
                    enabledNow: !playback.reporting
                    onClicked: if (enabledNow) playback.makeReport()
                }
                RowWord { visible: playback.reporting; text: qsTr("asking the sound system and the driver") }
            }
            Field {
                Layout.fillWidth: true
                visible: page.live
                hint: qsTr("Filter the last 200 events across all outputs")
                clearable: true
                Component.onCompleted: text = playback.eventFilter
                onTextChanged: playback.eventFilter = text
            }
            TextPanel {
                Layout.fillWidth: true
                Layout.fillHeight: true
                text: page.displayed
                Layout.minimumHeight: 120
            }

            Label2 {
                Layout.fillWidth: true
                Layout.maximumWidth: 860
                Layout.topMargin: 8
                wrapMode: Text.Wrap
                visible: !page.live && playback.checkable
                text: qsTr("A silent check: digital silence in every format and at every rate the output says it takes, about two seconds each, then what really happened "
                           + "(whether it opened, what the driver set the device to, how fast it took the samples). Arietta plays nothing meanwhile. Turn the volume down first all the same: "
                           + "a device that misreads a format can make noise of silence, and DSD silence read as PCM is a thump.")
            }
            Flow {
                Layout.fillWidth: true
                spacing: 8
                visible: !page.live && playback.checkable
                // While music sounds the output is not free; paused, the music lets go of it for the check
                // and stays where it was.
                TextButton {
                    text: qsTr("Check it")
                    enabledNow: !playback.checking && page.outputFree
                    onClicked: if (enabledNow) playback.checkOutput(false)
                }
                TextButton {
                    text: qsTr("With DSD too")
                    enabledNow: !playback.checking && page.outputFree
                    onClicked: if (enabledNow) playback.checkOutput(true)
                }
            }

            Label2 {
                Layout.fillWidth: true
                Layout.maximumWidth: 860
                Layout.topMargin: 8
                wrapMode: Text.Wrap
                visible: !page.live && playback.checkable
                text: qsTr("The bit-perfect self-test, which is heard: a pattern of noise, 40 dB below full scale at its loudest, about four seconds at each rate the output takes, "
                           + "played through the output with everything Arietta does to music now (the volume, the equaliser and the other settings of the sound), and recorded back "
                           + "from where the output's sound can be had again: the sound system's own recording of the output, or an input cabled to the output's digital output "
                           + "(or the card's own loopback). Then whether every sample came back as it was sent, and if not, what became of it: a volume, dither, bits cut, "
                           + "resampling, samples lost or repeated, channels moved. Turn the volume down first and take off headphones.")
            }
            Flow {
                Layout.fillWidth: true
                spacing: 8
                visible: !page.live && playback.checkable
                RowWord {
                    visible: playback.captures.length > 0
                    text: qsTr("Record from")
                }
                Choice {
                    name: qsTr("Record from")
                    visible: playback.captures.length > 0
                    lights: false
                    options: playback.captures
                    value: page.capture
                    onChosen: value => page.capture = value
                }
                TextButton {
                    text: qsTr("Play the pattern")
                    visible: playback.captures.length > 0
                    enabledNow: !playback.checking && page.outputFree
                    onClicked: if (enabledNow) playback.selfTest(page.capture)
                }
                RowWord {
                    width: Math.min(implicitWidth, parent.width, 860)
                    visible: playback.capturesKnown && playback.captures.length === 0
                    text: qsTr("Nothing here can record what this output plays: through PipeWire its own recording of the output does, and played directly an input of this computer does.")
                }
            }
            Flow {
                id: underWay
                Layout.fillWidth: true
                spacing: 8
                visible: !page.live && playback.checkable && (playback.checking || !page.outputFree || playback.check.length > 0)
                RowWord {
                    visible: !playback.checking && !page.outputFree
                    text: qsTr("Pause or stop the music first: the check needs the output to itself.")
                }
                TextButton {
                    text: qsTr("Stop")
                    visible: playback.checking
                    onClicked: playback.stopCheck()
                }
                TextButton {
                    id: copyCheckButton
                    text: qsTr("Copy")
                    visible: !playback.checking && playback.check.length > 0
                    onClicked: {
                        playback.copyCheck()
                        copyCheckButton.said(qsTr("copied"))
                    }
                }
                RowWord { visible: playback.checking; text: playback.selfTesting ? qsTr("playing the pattern") : qsTr("checking") }
            }
            TextPanel {
                Layout.fillWidth: true
                Layout.preferredHeight: 220
                visible: !page.live && playback.checkable && playback.check.length > 0
                text: playback.check
            }
        }
    }
}
