// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
pragma Singleton
import QtQuick

// The look in one place: the colours and the typeface of the logo (see branding/README.md).
// Two grounds: the night (the look Arietta was made in) and paper, a light one for those who
// set their system so; `light` is set by Main.qml from the setting "theme" (the system's, dark
// or light) and the system's own scheme (Qt.styleHints.colorScheme), and every colour follows.
QtObject {
    property bool compact: false
    property bool artTint: false
    property bool light: false
    // More contrast, for eyes that need it (Settings, "The window"): then every text colour stands
    // at least 4.5 : 1 against every ground, and lines at 3 : 1 (WCAG 2.2, AA). The usual look keeps
    // a quieter colour: hints and what matters least.
    property bool more: false
    readonly property color night: light ? "#F5F2EB" : "#131316"       // the window
    readonly property color panel: light ? "#EAE6DD" : "#1B1B20"       // the rail and the bar
    readonly property color raised: light ? "#DFDAD0" : "#24242B"      // what lies on a panel, and what the pointer is over
    readonly property color line: light ? (more ? "#8A857B" : "#D2CCC0") : (more ? "#72727F" : "#2E2E36")
    readonly property color chosen: light ? (more ? "#F0BBA9" : "#F6D8CC") : (more ? "#5A3328" : "#33221E")   // the rows chosen in a list
    readonly property color paper: light ? "#19191D" : "#F3EFE7"       // text
    readonly property color dim: light ? (more ? "#33322E" : "#5B5852") : (more ? "#CFCBC3" : "#B3AEA4")         // text that matters less
    readonly property color faint: light ? (more ? "#57544E" : "#77736D") : (more ? "#96928B" : "#86827B")
    readonly property color signal: light ? "#C9391A" : "#FF5A36"
    // The logo for the ground (branding/logo: its letters are the night's colour on paper).
    readonly property string logotype: light ? "qrc:/arietta/branding/logo/arietta-logotype.svg" : "qrc:/arietta/branding/logo/arietta-logotype-on-dark.svg"
    readonly property string mark: light ? "qrc:/arietta/branding/logo/arietta-mark.svg" : "qrc:/arietta/branding/logo/arietta-mark-on-dark.svg"

    // Arietta Sans for the app's own words and for numbers; names of music stay in the system's
    // text font, which has every script.
    readonly property string face: "Arietta Sans"
    readonly property int small: 12
    readonly property int normal: 14
    readonly property int large: 22
    readonly property int huge: 34
    readonly property int gap: 16

    // How wide a word of Arietta's own in small capitals is (a heading of a table), so that a column is
    // as wide as its heading needs in the language in use.
    readonly property FontMetrics capitals: FontMetrics {
        font.family: "Arietta Sans"
        font.pixelSize: 12
        font.capitalization: Font.AllUppercase
        font.letterSpacing: 1.2
    }
    readonly property FontMetrics words: FontMetrics {
        font.family: "Arietta Sans"
        font.pixelSize: 12
    }
    function wordWidth(word) { return Math.ceil(words.advanceWidth(word)) + 2 }
    function headingWidth(word) { return Math.ceil(capitals.advanceWidth(word)) + 18 }      // with the mark of the order beside it
}
