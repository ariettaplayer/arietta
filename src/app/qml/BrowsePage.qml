// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls.Basic

// Lists and grids keep their current row and scroll offset while another
// page is on top. Return the keys to the same view or link on Back.
Item {
    required property list<Item> navigationViews
    property Item returnView: null

    function focusedView(includeMenu) {
        for (const view of navigationViews)
            if (view.activeFocus || (includeMenu && view.menuFromKeyboard === true)) return view
        return null
    }
    StackView.onDeactivating: returnView = focusedView(true)
    // A closing row menu can return focus to an already hidden list.
    StackView.onDeactivated: Qt.callLater(releaseHiddenFocus)
    function releaseHiddenFocus() {
        if (StackView.status !== StackView.Inactive) return
        const view = focusedView(false)
        if (view) {
            returnView = view
            ApplicationWindow.window.keysOff()
        }
    }
    StackView.onRemoved: returnView = null
    StackView.onActivated: if (returnView) Qt.callLater(restoreFocus)
    function restoreFocus() {
        if (StackView.status !== StackView.Active) return
        if (returnView && returnView.visible && returnView.enabled && (!("count" in returnView) || returnView.count > 0))
            returnView.forceActiveFocus(Qt.BacktabFocusReason)
        returnView = null
    }
}
