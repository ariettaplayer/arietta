// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts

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

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 24
        spacing: 12

        Label2 {
            Layout.fillWidth: true
            Layout.maximumWidth: 860
            wrapMode: Text.Wrap
            text: qsTr("What Arietta, the sound system and the driver know about the output in use: the formats and rates it takes, how it is connected, how the system describes it. "
                       + "It names no music and nothing about you or this computer beyond its system and its sound devices. Read it, copy it, and put it into your report of what went wrong, "
                       + "with what you heard and what Arietta said in your own words.")
        }
        RowLayout {
            spacing: 8
            TextButton {
                id: copyButton
                strong: true
                text: qsTr("Copy")
                enabledNow: !playback.reporting && playback.report.length > 0
                onClicked: {
                    if (!enabledNow) return
                    playback.copyReport()
                    copyButton.said(qsTr("copied"))
                }
            }
            TextButton {
                text: qsTr("Make it again")
                enabledNow: !playback.reporting
                onClicked: if (enabledNow) playback.makeReport()
            }
            Label2 { visible: playback.reporting; text: qsTr("asking the sound system and the driver") }
        }
        TextPanel {
            Layout.fillWidth: true
            Layout.fillHeight: true
            text: playback.report
        }

        Label2 {
            Layout.fillWidth: true
            Layout.maximumWidth: 860
            Layout.topMargin: 8
            wrapMode: Text.Wrap
            visible: playback.checkable
            text: qsTr("A silent check: digital silence in every format and at every rate the output says it takes, about two seconds each, then what really happened "
                       + "(whether it opened, what the driver set the device to, how fast it took the samples). Arietta plays nothing meanwhile. Turn the volume down first all the same: "
                       + "a device that misreads a format can make noise of silence, and DSD silence read as PCM is a thump.")
        }
        RowLayout {
            spacing: 8
            visible: playback.checkable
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
            visible: playback.checkable
            text: qsTr("The bit-perfect self-test, which is heard: a pattern of noise, 40 dB below full scale at its loudest, about four seconds at each rate the output takes, "
                       + "played through the output with everything Arietta does to music now (the volume, the equaliser and the other settings of the sound), and recorded back "
                       + "from where the output's sound can be had again: the sound system's own recording of the output, or an input cabled to the output's digital output "
                       + "(or the card's own loopback). Then whether every sample came back as it was sent, and if not, what became of it: a volume, dither, bits cut, "
                       + "resampling, samples lost or repeated, channels moved. Turn the volume down first and take off headphones.")
        }
        RowLayout {
            spacing: 8
            visible: playback.checkable
            Label2 {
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
            Label2 {
                Layout.fillWidth: true
                Layout.maximumWidth: 860
                wrapMode: Text.Wrap
                visible: playback.capturesKnown && playback.captures.length === 0
                text: qsTr("Nothing here can record what this output plays: through PipeWire its own recording of the output does, and played directly an input of this computer does.")
            }
        }
        RowLayout {
            spacing: 8
            visible: playback.checkable && (playback.checking || !page.outputFree || playback.check.length > 0)
            Label2 {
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
            Label2 { visible: playback.checking; text: playback.selfTesting ? qsTr("playing the pattern") : qsTr("checking") }
        }
        TextPanel {
            Layout.fillWidth: true
            Layout.preferredHeight: 220
            visible: playback.checkable && playback.check.length > 0
            text: playback.check
        }
    }
}
