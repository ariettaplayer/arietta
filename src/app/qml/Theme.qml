// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
pragma Singleton
import QtQuick

// The look in one place: the colours and the typeface of the logo (see branding/README.md).
QtObject {
    readonly property color night: "#131316"       // the window
    readonly property color panel: "#1B1B20"       // the rail and the bar
    readonly property color raised: "#24242B"      // what lies on a panel, and what the pointer is over
    // More contrast, for eyes that need it (Settings, "The window"): then every text colour stands
    // at least 4.5 : 1 against every ground, and lines at 3 : 1 (WCAG 2.2, AA). The usual look keeps
    // the faint words faint (2.7 : 1): hints and what matters least.
    property bool more: false
    readonly property color line: more ? "#72727F" : "#2E2E36"
    readonly property color chosen: more ? "#5A3328" : "#33221E"   // the rows chosen in a list
    readonly property color paper: "#F3EFE7"       // text
    readonly property color dim: more ? "#CFCBC3" : "#9B978F"         // text that matters less
    readonly property color faint: more ? "#96928B" : "#5E5B56"
    readonly property color signal: "#FF5A36"

    // Arietta Sans for the app's own words and for numbers; names of music stay in the system's
    // text font, which has every script.
    readonly property string face: "Arietta Sans"
    readonly property int small: 12
    readonly property int normal: 14
    readonly property int large: 22
    readonly property int huge: 34
    readonly property int gap: 16
}
