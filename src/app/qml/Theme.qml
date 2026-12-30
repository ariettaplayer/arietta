// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
pragma Singleton
import QtQuick

// The look in one place: the colours and the typeface of the logo (see branding/README.md).
// Two grounds: the night (the look Arietta was made in) and paper, a light one for those who
// set their system so; `light` is set by Main.qml from the setting "theme" (the system's, dark
// or light) and the system's own scheme (Qt.styleHints.colorScheme), and every colour follows.
QtObject {
    id: theme
    property bool compact: false
    property bool light: false
    // The window takes the colour of the cover that plays (Settings, General): all of it on "Now
    // playing", a hint on the other pages. `tone` is that colour (cover_colour.h) as far as the page takes
    // it; Main.qml sets it, and it glides there in `glide` milliseconds.
    property bool artTint: true
    property vector3d tone: Qt.vector3d(0, 0, 0)
    property int glide: 900
    Behavior on tone { Vector3dAnimation { duration: theme.glide; easing.type: Easing.InOutSine } }
    // More contrast, for eyes that need it (Settings, "The window"): then every text colour stands
    // at least 4.5 : 1 against every ground, and lines at 3 : 1 (WCAG 2.2, AA). The usual look keeps
    // a quieter colour: hints and what matters least. No cover's colour then.
    property bool more: false

    // The grounds, plain and in a cover's tone (Tones.tinted: how much lighter, how much colour).
    readonly property color plainNight: light ? "#F5F2EB" : "#131316"
    readonly property color night: Tones.tinted(plainNight, tone, light ? -0.030 : 0.068, light ? 0.022 : 0.034)       // the window
    readonly property color deep: Tones.tinted(light ? "#EAE6DD" : "#0C0C0E", tone, light ? -0.040 : 0.044, light ? 0.032 : 0.027)     // the rail, and the panel beside what plays
    readonly property color panel: Tones.tinted(light ? "#EAE6DD" : "#1B1B20", tone, light ? -0.030 : 0.064, light ? 0.028 : 0.037)    // fields, lists that open
    readonly property color raised: Tones.tinted(light ? "#DFDAD0" : "#24242B", tone, light ? -0.030 : 0.075, light ? 0.034 : 0.040)   // keys and buttons, and what the pointer is over
    readonly property color plainLine: light ? (more ? "#8A857B" : "#D2CCC0") : (more ? "#72727F" : "#2E2E36")
    readonly property color line: Tones.tinted(plainLine, tone, light ? -0.045 : 0.085, light ? 0.034 : 0.040)
    readonly property color chosen: Tones.tinted(light ? (more ? "#F0BBA9" : "#F6D8CC") : (more ? "#5A3328" : "#33221E"), tone, light ? -0.030 : 0.055, 0.030)   // the rows chosen in a list
    // What is written on them: as it is where that can be read (4.5 : 1), else as much lighter or darker as it takes.
    readonly property color paper: light ? "#19191D" : "#F3EFE7"       // text
    readonly property color plainDim: light ? (more ? "#33322E" : "#5B5852") : (more ? "#CFCBC3" : "#B3AEA4")
    readonly property color dim: Tones.legible(plainDim, raised, 4.5)         // text that matters less
    readonly property color faint: Tones.legible(light ? (more ? "#57544E" : "#77736D") : (more ? "#96928B" : "#86827B"), light ? deep : night, light ? 3.7 : 4.5)
    readonly property color signal: Tones.legible(light ? "#C9391A" : "#FF5A36", light ? deep : raised, 4.05)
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
    readonly property int edge: 20        // where every page begins: under its heading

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
