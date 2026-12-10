// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
.pragma library

// The keys every list and grid of the window understands (KeyedList.qml, AlbumGrid.qml).
// A list is one stop for Tab: the arrows go through its rows (the view's own), Home and End to
// the first and last, Page Up and Down by what is in view; Enter does what a double click on
// the row does; the menu key or Shift+F10 opens what else can be done with it. Tab leaves the
// rows: to the controls above them in the view, if there are any (the view's header: "Play all"
// and the like), and from there out; Shift+Tab goes back to what came before the view.
// `chosen(index)` and `menuAsked(index, over)` are the view's signals; true if the key was taken.
function press(view, event) {
    const mods = event.modifiers & ~Qt.KeypadModifier
    const at = view.currentIndex
    if (event.key === Qt.Key_Tab && mods === Qt.NoModifier) return leave(view, true)
    if (event.key === Qt.Key_Backtab || (event.key === Qt.Key_Tab && mods === Qt.ShiftModifier)) return leave(view, false)
    if (view.count === 0) return false
    if ((event.key === Qt.Key_Return || event.key === Qt.Key_Enter) && mods === Qt.NoModifier) {
        if (at >= 0) view.chosen(at)
        return true
    }
    if (event.key === Qt.Key_Menu || (event.key === Qt.Key_F10 && mods === Qt.ShiftModifier)) {
        if (at >= 0) {
            if (view.askMenu) view.askMenu(at, view.currentItem)
            else view.menuAsked(at, view.currentItem)
        }
        return true
    }
    if (mods !== Qt.NoModifier) return false
    const page = Math.max(1, pageOf(view))
    if (event.key === Qt.Key_Home) view.currentIndex = 0
    else if (event.key === Qt.Key_End) view.currentIndex = view.count - 1
    else if (event.key === Qt.Key_PageDown) view.currentIndex = Math.min(view.count - 1, Math.max(at, 0) + page)
    else if (event.key === Qt.Key_PageUp) view.currentIndex = Math.max(0, at - page)
    else return false
    return true
}

// How many rows (or tiles) are in view at once.
function pageOf(view) {
    const item = view.currentItem
    const high = view.cellHeight !== undefined ? view.cellHeight : item ? item.height : 40
    const across = view.cellWidth !== undefined && view.cellWidth > 0 ? Math.max(1, Math.floor(view.width / view.cellWidth)) : 1
    return Math.max(1, Math.floor(view.height / Math.max(1, high))) * across
}

// Tab from a row: forward, the first control after the view in the order of Tab, which is the
// first one inside it (its header) if it has any; back, what comes before the view.
function leave(view, forward) {
    const next = view.nextItemInFocusChain(forward)
    if (!next || next === view) return false
    next.forceActiveFocus(forward ? Qt.TabFocusReason : Qt.BacktabFocusReason)
    return true
}

// Choosing many in a list of tracks (KeyedList.qml with a `keyRole`): Ctrl+A all, Escape none
// (while several are chosen), Ctrl+Space the row the keys are on, Shift with a key that moves
// the rows from where the choosing began to where the keys land. A plain move is left to the
// view, and the row it lands on is chosen while no more than one is (`followKeys`).
function choose(view, event) {
    if (!view.keyRole || view.count === 0) return false
    const mods = event.modifiers & ~Qt.KeypadModifier
    if (event.key === Qt.Key_A && mods === Qt.ControlModifier) {
        view.chooseAll()
        return true
    }
    if (event.key === Qt.Key_Escape && mods === Qt.NoModifier && view.many) {
        view.chooseNone()
        return true
    }
    if (event.key === Qt.Key_Space && mods === Qt.ControlModifier) {
        if (view.currentIndex >= 0) view.toggleAt(view.currentIndex)
        return true
    }
    const to = moved(view, event.key)
    if (to < 0) return false
    if (mods === Qt.ShiftModifier) {
        const from = view.anchor >= 0 && view.anchor < view.count ? view.anchor : Math.max(view.currentIndex, 0)
        view.anchor = from
        view.currentIndex = to
        view.chooseRange(from, to, false)
        return true
    }
    if (mods === Qt.NoModifier) {
        view.followKeys = true
        Qt.callLater(() => { view.followKeys = false })
    }
    return false
}

// Where a key that moves through the rows goes; -1 for another key.
function moved(view, key) {
    const at = view.currentIndex, last = view.count - 1, page = Math.max(1, pageOf(view))
    if (key === Qt.Key_Up) return Math.max(0, at - 1)
    if (key === Qt.Key_Down) return Math.min(last, Math.max(at, 0) + (at < 0 ? 0 : 1))
    if (key === Qt.Key_Home) return 0
    if (key === Qt.Key_End) return last
    if (key === Qt.Key_PageUp) return Math.max(0, at - page)
    if (key === Qt.Key_PageDown) return Math.min(last, Math.max(at, 0) + page)
    return -1
}

// The keys the window has shortcuts of its own for, which a list that has the keys takes first:
// Escape, while several rows are chosen (none are then; the next Escape is the window's).
function overrides(view, event) {
    const mods = event.modifiers & ~Qt.KeypadModifier
    return !!view.keyRole && view.many && event.key === Qt.Key_Escape && mods === Qt.NoModifier
}
