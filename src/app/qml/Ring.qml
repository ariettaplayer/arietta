// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick

// The outline round what the keyboard is on: where Space or Enter would act. Shown only while
// the keys are there, which a click never puts them (Press.qml).
Rectangle {
    property bool shown: false
    anchors.fill: parent
    visible: shown
    z: 5
    color: "transparent"
    border.color: Theme.signal
    border.width: 2
}
