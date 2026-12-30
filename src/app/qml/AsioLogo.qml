// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Layouts

// Steinberg's logo as they give it for dark grounds, on a dark ground of its own in both looks.
Rectangle {
    Layout.preferredWidth: 88
    Layout.preferredHeight: 58
    color: "#131316"
    Image {
        anchors.fill: parent
        anchors.margins: 6
        source: "qrc:/arietta/asio/asio-compatible-logo-white.svg"
        sourceSize.width: 144
        sourceSize.height: 92
        fillMode: Image.PreserveAspectFit
        Accessible.role: Accessible.Graphic
        Accessible.name: qsTr("ASIO compatible")
    }
}
