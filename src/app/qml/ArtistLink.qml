// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls.Basic

// Keep unknown credits as plain text. A row offers the same action on its menu.
Text {
    id: credit
    readonly property alias focusTarget: link
    property alias withKeys: link.withKeys
    property bool keyed: true
    property var track: 0
    // A guest on a compilation need not have an album under their own name.
    readonly property bool guest: !person && track > 0 && text.length > 0 && (library.trackLinks(track).artists || []).includes(text)
    property color ink: Theme.dim
    readonly property var person: ApplicationWindow.window?.artistId(text) ?? 0
    textFormat: Text.PlainText
    elide: Text.ElideRight
    font.pixelSize: Theme.normal
    font.underline: link.containsMouse && link.enabled
    color: font.underline ? Theme.signal : ink
    Press {
        id: link
        anchors.fill: undefined
        width: Math.min(credit.width, credit.implicitWidth)
        height: credit.height
        enabled: credit.person > 0 || credit.guest
        keyed: credit.keyed
        role: Accessible.Link
        name: qsTr("Open artist %1").arg(credit.text)
        onActivated: credit.guest ? ApplicationWindow.window.related("artist", credit.text) : ApplicationWindow.window.openArtist(credit.person)
    }
}
