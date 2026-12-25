// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts

// Settings' fifth part: which Arietta this is (its version and commit), who makes it and where
// it is, its licence, what it is made of with the versions in use, the system it runs on, and
// where it keeps its things (about.h). Nothing here asks anybody anything: the links open in the
// browser when pressed.
ColumnLayout {
    id: part
    spacing: 12
    property bool licenceShown: false
    property bool copied: false
    // In a small window the columns of its tables stand closer.
    readonly property bool wide: width > 820

    // What each part is used for, in the window's words (about.h names it by a key).
    function useOf(key) {
        switch (key) {
        case "window": return qsTr("the window")
        case "decoding": return qsTr("reading and decoding most kinds of file, and stations")
        case "cd": return qsTr("audio CDs and ripping")
        case "game": return qsTr("the music of game consoles")
        case "speed": return qsTr("speed and pitch")
        case "cast": return qsTr("Google Cast")
        case "text": return qsTr("guessing how old texts were written")
        case "sacd": return qsTr("SACD images and DSDIFF files")
        case "dst": return qsTr("DST-compressed DSD")
        case "asio": return qsTr("ASIO® drivers")
        case "tags": return qsTr("the names in files")
        case "library": return qsTr("the library")
        case "typeface": return qsTr("Arietta's own words and numbers")
        case "fold": return qsTr("searching without regard to accents and capitals")
        }
        return ""
    }
    function placeOf(key) {
        switch (key) {
        case "library": return qsTr("The library, its playlists, equalisers and filters")
        case "state": return qsTr("The settings and the queue")
        case "cache": return qsTr("Copies of pictures and other things it can make again")
        }
        return ""
    }
    function licenceOf(id) {
        return id === "blessing" ? qsTr("public domain") : id
    }
    // For a line of styled text: `what` in the signal colour.
    function inSignal(what) {
        const clean = what.replace(/&/g, "&amp;").replace(/</g, "&lt;")
        return "<font color=\"" + Theme.signal + "\">" + clean + "</font>"
    }

    // Name, version and who makes it.
    RowLayout {
        Layout.topMargin: 18
        spacing: 20
        Image {
            source: Theme.mark
            Layout.preferredWidth: 72
            Layout.preferredHeight: 72
            sourceSize.width: 144
            sourceSize.height: 144
            fillMode: Image.PreserveAspectFit
            Accessible.ignored: true
        }
        ColumnLayout {
            spacing: 4
            Text {
                textFormat: Text.PlainText
                text: "ARIETTA"
                color: Theme.paper
                font.family: Theme.face
                font.pixelSize: Theme.huge
                font.letterSpacing: 4
            }
            Label2 {
                text: about.commit.length > 0 ? qsTr("Version %1 (%2)").arg(about.version).arg(about.commit) : qsTr("Version %1").arg(about.version)
                color: Theme.paper
                font.pixelSize: Theme.normal
            }
            // The maker's name in the signal colour: one sentence, the name put in styled.
            Label2 {
                textFormat: Text.StyledText
                text: qsTr("By %1 and Arietta's contributors").arg(part.inSignal(about.maker))
                font.pixelSize: Theme.normal
                Accessible.name: qsTr("By %1 and Arietta's contributors").arg(about.maker)
            }
        }
    }
    Label2 {
        Layout.fillWidth: true
        Layout.maximumWidth: 860
        wrapMode: Text.Wrap
        font.pixelSize: Theme.normal
        text: qsTr("A music player for every kind of file, bit-perfect PCM and native DSD, with the way to the device shown step by step.")
    }
    Flow {
        Layout.fillWidth: true
        spacing: 8
        TextButton { text: qsTr("Website"); name: qsTr("Arietta's website"); onClicked: Qt.openUrlExternally(about.site) }
        TextButton { text: qsTr("Source code"); name: qsTr("Arietta's source code"); onClicked: Qt.openUrlExternally(about.address) }
        TextButton { text: qsTr("What is new"); name: qsTr("What is new in each release"); onClicked: Qt.openUrlExternally(about.releasesPage) }
        TextButton { text: qsTr("Privacy"); name: qsTr("Arietta's privacy policy"); onClicked: Qt.openUrlExternally(about.privacyPage) }
        TextButton { text: qsTr("Report a problem"); name: qsTr("Report a problem on GitHub"); onClicked: Qt.openUrlExternally(about.problemPage) }
        TextButton { text: qsTr("Write an email"); name: qsTr("Write an email about a problem to %1").arg(about.mail); onClicked: Qt.openUrlExternally(about.mailPage) }
        TextButton { visible: !about.store; text: qsTr("Support it"); name: qsTr("Support Arietta on Liberapay"); onClicked: Qt.openUrlExternally(about.supportPage) }
        TextButton {
            text: part.copied ? qsTr("Copied") : qsTr("Copy these details")
            name: qsTr("Copy the version and the versions of what Arietta is made of, for a report")
            lit: part.copied
            onClicked: {
                about.copyDetails()
                part.copied = true
                copiedTimer.restart()
            }
            Timer { id: copiedTimer; interval: 2000; onTriggered: part.copied = false }
        }
    }

    Label2 {
        objectName: "aboutMail"
        Layout.fillWidth: true
        Layout.maximumWidth: 860
        wrapMode: Text.Wrap
        font.pixelSize: Theme.normal
        color: Theme.dim
        text: qsTr("Problems are reported on GitHub; without an account there, write to %1. \"Copy these details\" puts what a report needs on the clipboard.").arg(about.mail)
    }

    // The licence.
    Label2 {
        Layout.topMargin: 28
        text: qsTr("Licence")
        caps: true
        font.pixelSize: Theme.normal
        color: Theme.signal
    }
    Label2 {
        Layout.fillWidth: true
        Layout.maximumWidth: 860
        wrapMode: Text.Wrap
        font.pixelSize: Theme.normal
        text: (about.windows ? qsTr("Arietta is free software: you may use it, share it, study and change it under the GNU General Public License. Its own code is under version 3 or later; the Windows programs as a whole are under version 3 only, as Steinberg's ASIO® SDK, which they are built with, is.")
                             : qsTr("Arietta is free software: you may use it, share it, study and change it under the GNU General Public License, version 3 or later."))
              + " " + qsTr("It comes with no warranty. The typeface Arietta Sans is under the SIL Open Font License 1.1, the logo and icons under CC BY-SA 4.0.")
    }
    TextButton {
        text: part.licenceShown ? qsTr("Hide the licence") : qsTr("Read the licence")
        onClicked: part.licenceShown = !part.licenceShown
    }
    ScrollView {
        visible: part.licenceShown
        Layout.fillWidth: true
        Layout.maximumWidth: 860
        Layout.preferredHeight: 360
        clip: true
        TextArea {
            textFormat: TextEdit.PlainText
            readOnly: true
            wrapMode: TextEdit.Wrap
            text: part.licenceShown ? about.licenceText : ""
            color: Theme.dim
            font.pixelSize: Theme.small
            background: Rectangle { color: Theme.panel; border.color: Theme.line }
            Accessible.name: qsTr("The GNU General Public License")
            EditMenu {}
        }
    }
    // ASIO® on Windows: Steinberg's logo and words wherever ASIO is named, as its licence asks.
    RowLayout {
        visible: about.windows
        Layout.fillWidth: true
        Layout.maximumWidth: 860
        spacing: 16
        Image {
            source: "qrc:/arietta/asio/asio-compatible-logo-white.svg"
            Layout.preferredWidth: 72
            Layout.preferredHeight: 46
            sourceSize.width: 144
            sourceSize.height: 92
            fillMode: Image.PreserveAspectFit
            Accessible.role: Accessible.Graphic
            Accessible.name: qsTr("ASIO compatible")
        }
        Label2 {
            Layout.fillWidth: true
            font.pixelSize: Theme.normal
            lineHeight: 1.2
            wrapMode: Text.Wrap
            text: qsTr("ASIO is a registered trademark of Steinberg Media Technologies GmbH.")
        }
    }

    // What it is made of.
    Label2 {
        Layout.topMargin: 28
        text: qsTr("Made with")
        caps: true
        font.pixelSize: Theme.normal
        color: Theme.signal
    }
    Repeater {
        model: about.parts
        RowLayout {
            required property var modelData
            Layout.fillWidth: true
            Layout.maximumWidth: 1100
            spacing: 16
            Label2 {
                text: modelData.name
                color: Theme.paper
                font.pixelSize: Theme.normal
                Layout.preferredWidth: part.wide ? 260 : 170
                Layout.maximumWidth: part.wide ? 260 : 170
                wrapMode: Text.Wrap
                elide: Text.ElideNone
            }
            Label2 {
                text: modelData.version
                font.pixelSize: Theme.normal
                Layout.preferredWidth: part.wide ? 90 : 70
                Layout.maximumWidth: part.wide ? 90 : 70
                wrapMode: Text.Wrap
                elide: Text.ElideNone
            }
            Label2 {
                text: part.useOf(modelData.use)
                font.pixelSize: Theme.normal
                Layout.fillWidth: true
                Layout.minimumWidth: 100
                Layout.preferredWidth: 380
                Layout.maximumWidth: 380
                wrapMode: Text.Wrap
                elide: Text.ElideNone
            }
            Label2 {
                text: part.licenceOf(modelData.licence)
                font.pixelSize: Theme.normal
                Layout.fillWidth: true
                Layout.minimumWidth: 100
                Layout.preferredWidth: 300
                wrapMode: Text.Wrap
                elide: Text.ElideNone
            }
        }
    }
    Label2 {
        Layout.fillWidth: true
        Layout.maximumWidth: 860
        wrapMode: Text.Wrap
        font.pixelSize: Theme.normal
        text: qsTr("Names of albums and discs come from MusicBrainz (its names CC0, its genres CC BY-NC-SA 3.0), rips are checked against AccurateRip and the CUETools database, stations come from radio-browser.info and the words of songs from LRCLIB: each only when you ask for it. SACD, DSD, Dolby, DTS, Google Cast, AirPlay and other names of formats and products are trademarks of their owners; Arietta is not affiliated with any of them.")
    }

    // This computer, and where Arietta keeps things.
    Label2 {
        Layout.topMargin: 28
        text: qsTr("On this computer")
        caps: true
        font.pixelSize: Theme.normal
        color: Theme.signal
    }
    RowLayout {
        visible: about.system.length > 0
        Layout.fillWidth: true
        spacing: 8
        Label2 { text: qsTr("System"); Layout.preferredWidth: part.wide ? 260 : 170; font.pixelSize: Theme.normal }
        Label2 { text: about.system; color: Theme.paper; font.pixelSize: Theme.normal; Layout.fillWidth: true; wrapMode: Text.Wrap; elide: Text.ElideNone }
    }
    Repeater {
        model: about.places
        RowLayout {
            required property var modelData
            Layout.fillWidth: true
            spacing: 8
            Label2 {
                text: part.placeOf(modelData.what)
                Layout.preferredWidth: part.wide ? 260 : 170
                Layout.maximumWidth: part.wide ? 260 : 170
                wrapMode: Text.Wrap
                elide: Text.ElideNone
                font.pixelSize: Theme.normal
            }
            Label2 {
                text: modelData.path
                color: Theme.paper
                font.pixelSize: Theme.normal
                Layout.fillWidth: true
                Layout.maximumWidth: 520
                elide: Text.ElideMiddle
            }
            TextButton {
                text: qsTr("Show")
                name: qsTr("Show the folder of: %1").arg(part.placeOf(modelData.what))
                onClicked: about.showPlace(modelData.path)
            }
        }
    }
    Item { Layout.preferredHeight: 24 }
}
