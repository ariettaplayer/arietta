// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick

// The app's own words: Arietta Sans, in capitals where it labels something.
Text {
    textFormat: Text.PlainText
    property bool caps: false
    color: Theme.dim
    font.family: Theme.face
    font.pixelSize: Theme.small
    font.capitalization: caps ? Font.AllUppercase : Font.MixedCase
    font.letterSpacing: caps ? 1.2 : 0
    elide: Text.ElideRight
}
