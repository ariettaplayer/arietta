// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick

// A word among buttons and fields that go on in the next line (a Flow): as high as they are, so that it
// stands in their middle, and never wider than the line.
Label2 {
    height: Math.max(34, implicitHeight)
    width: Math.min(implicitWidth, parent ? parent.width : implicitWidth)
    verticalAlignment: Text.AlignVCenter
    wrapMode: Text.Wrap
    elide: Text.ElideNone
}
