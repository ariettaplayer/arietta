// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls.Basic
import "ViewKeys.js" as ViewKeys

// A list that the keyboard and a screen reader can use as well as the pointer (ViewKeys.js):
// one stop for Tab, the arrows through its rows, Enter for `chosen`, the menu key, Shift+F10 or
// a right click for `menuAsked`, which the page answers with `offer([{ text, act }], over)`.
// A row (the delegate) says what it is with Accessible.name, and draws `Ring` while it is the
// current row and the list has the keys (`keysHere`).
//
// A list of tracks chooses many (`keyRole`: the role that tells its rows apart). A click chooses
// a row, Ctrl+click adds one or takes it away, Shift+click the rows from the last one chosen to
// here; from the keyboard Shift with the arrows (and Home, End, Page Up and Down), Ctrl+Space for
// the row the keys are on, Ctrl+A for all, Escape for none; a plain move of the keys chooses the
// row they land on while no more than one is chosen. A row asks `isChosen(its key)` (bound to
// `chosenVersion`). While more than one is chosen, a bar under the rows offers `manyDeeds()`
// ([{ text, act, enabled }]: `act(over)`, over the button pressed or the row), and so does the
// row menu of a chosen row; `trackDeeds(ids, played)` makes those for tracks of the library.
ListView {
    id: view
    property string name                   // the list's own name, for a screen reader
    property string keyRole: ""            // "": one row at a time, as before
    property var manyDeeds: null
    readonly property bool keysHere: activeFocus
    signal chosen(int index)
    signal menuAsked(int index, Item over)
    signal otherKey(var event)             // a key the list itself did not take (the page may: a rating)

    // What is chosen, by the rows' keys (key: true); what leaves the list leaves the choice.
    // A plain object, not a Set: QML's Set goes through all it holds for each key put in, 11 s
    // for a library of 100,000 tracks, in the window's thread.
    property var chosenKeys: ({})
    property int chosenCount: 0
    property int chosenVersion: 0
    property real chosenSeconds: 0
    property int anchor: -1                // where Shift chooses from
    property bool followKeys: false        // set while a plain key moves the current row
    readonly property bool many: chosenCount > 1

    function offer(actions, over) { menu.offer(actions, over) }
    function keyAt(index) { return index >= 0 && index < count ? model.value(index, keyRole) : undefined }
    // Where the row of that key is now, that was at `index` when its menu opened: the rows may have moved since (a filter
    // that had not come to bear yet, a scan). -1: it is gone.
    function placeOf(key, index) { return keyAt(index) === key ? index : model.values(keyRole).indexOf(key) }
    function isChosen(key) { return chosenVersion >= 0 && chosenKeys[key] === true }
    function isChosenAt(index) { return keyRole.length > 0 && isChosen(keyAt(index)) }
    function setChosen(keys, many) {
        chosenKeys = keys
        chosenCount = many
        chosenVersion++
        chosenSeconds = chosenCount > 1 ? chosenValues("seconds").reduce((sum, s) => sum + (Number(s) || 0), 0) : 0
    }
    function chooseOnly(index) {
        anchor = index
        const there = index >= 0 && index < count
        setChosen(there ? { [keyAt(index)]: true } : {}, there ? 1 : 0)
    }
    function toggleAt(index) {
        const keys = Object.assign({}, chosenKeys), key = keyAt(index), was = keys[key] === true
        if (was) delete keys[key]
        else keys[key] = true
        anchor = index
        setChosen(keys, chosenCount + (was ? -1 : 1))
    }
    // The rows from `from` to `to`, with what was chosen before (`keep`) or alone.
    function chooseRange(from, to, keep) {
        const all = model.values(keyRole), keys = keep ? Object.assign({}, chosenKeys) : {}
        let n = keep ? chosenCount : 0
        for (let i = Math.max(0, Math.min(from, to)); i <= Math.min(all.length - 1, Math.max(from, to)); ++i) {
            if (keys[all[i]] === true) continue
            keys[all[i]] = true
            ++n
        }
        setChosen(keys, n)
    }
    function chooseAll() { chooseRange(0, count - 1, false) }
    function chooseNone() { setChosen({}, 0) }
    // The places of the rows chosen, and one of their values, in the order of the list.
    function chosenRows() {
        const all = model.values(keyRole), rows = []
        for (let i = 0; i < all.length; ++i) if (chosenKeys[all[i]] === true) rows.push(i)
        return rows
    }
    function chosenValues(role) {
        if (chosenCount === 0) return []
        const all = model.values(keyRole), values = model.values(role), out = []
        for (let i = 0; i < all.length; ++i) if (chosenKeys[all[i]] === true) out.push(values[i])
        return out
    }
    function prune() {
        if (keyRole.length === 0 || chosenCount === 0) return
        const all = model.values(keyRole), keys = {}
        let n = 0
        for (let i = 0; i < all.length && n < chosenCount; ++i) {
            if (chosenKeys[all[i]] !== true || keys[all[i]] === true) continue
            keys[all[i]] = true
            ++n
        }
        if (n !== chosenCount) setChosen(keys, n)
        if (anchor >= count) anchor = -1
    }

    // A row clicked becomes the current one, so that the keyboard goes on from there.
    function clickedAt(index, modifiers) {
        if (keyRole.length > 0) {
            const mods = modifiers || Qt.NoModifier
            if (mods & Qt.ShiftModifier) chooseRange(anchor >= 0 ? anchor : index, index, (mods & Qt.ControlModifier) !== 0)
            else if (mods & Qt.ControlModifier) toggleAt(index)
            else chooseOnly(index)
        }
        currentIndex = index
    }
    function rightClickedAt(index, over) {
        if (keyRole.length > 0 && !isChosenAt(index)) chooseOnly(index)
        currentIndex = index
        askMenu(index, over)
    }
    // The menu of a row; of everything chosen, where the row is one of several chosen.
    function askMenu(index, over) {
        if (many && manyDeeds && isChosenAt(index)) offer(manyDeeds().concat([{ text: qsTr("Choose none"), act: () => view.chooseNone() }]), over)
        else menuAsked(index, over)
    }

    // What can be done with tracks of the library chosen in a list; `ids()` gives them when it is
    // done, `played()` the tracks to be heard for them, where those are others (the multichannel
    // form of a disc's tracks).
    function trackDeeds(ids, played) {
        const heard = played ?? ids
        const deeds = [{ text: qsTr("Play"), act: () => playback.playTracks(heard(), 0) },
                       { text: qsTr("Play next"), act: () => playback.queueTracks(heard(), true) },
                       { text: qsTr("Add to the queue"), act: () => playback.queueTracks(heard(), false) },
                       { text: qsTr("Add to a playlist…"), act: () => ApplicationWindow.window.choosePlaylist(heard(), 0, false) },
                       { text: qsTr("Rate…"), act: over => Qt.callLater(() => view.offer(view.ratingDeeds(ids), over || view.currentItem)) },
                       { text: qsTr("Show in the file manager"), act: () => library.showFiles(ids()) }]
        for (const tool of (playback.setting("tools", []) || [])) deeds.push({ text: qsTr("Open in %1").arg(tool.name), act: () => library.runToolOn(tool, ids()) })
        deeds.push({ text: qsTr("Write as other files…"), act: () => ApplicationWindow.window.openConvert({ tracks: heard() }) })
        return deeds
    }
    function ratingDeeds(ids) {
        const deeds = []
        for (let marks = 5; marks >= 1; --marks) deeds.push({ text: qsTr("Rated %1 of 5").arg(marks), act: () => playback.rateTracks(ids(), marks * 2) })
        deeds.push({ text: qsTr("Not rated"), act: () => playback.rateTracks(ids(), 0) })
        return deeds
    }

    activeFocusOnTab: count > 0
    keyNavigationEnabled: true
    highlightMoveDuration: 0
    Accessible.role: Accessible.List
    Accessible.name: name
    Accessible.description: keyRole.length > 0 ? qsTr("Ctrl+click, or Shift with the arrows, chooses several") : ""
    onActiveFocusChanged: if (activeFocus && count > 0 && (currentIndex < 0 || currentIndex >= count)) currentIndex = 0
    onCurrentIndexChanged: if (followKeys && keyRole.length > 0 && chosenCount <= 1) chooseOnly(currentIndex)
    onCountChanged: Qt.callLater(prune)
    Keys.onShortcutOverride: event => { if (ViewKeys.overrides(view, event)) event.accepted = true }
    Keys.onPressed: event => {
        Qt.callLater(view.clearOfBars)
        if (ViewKeys.choose(view, event) || ViewKeys.press(view, event)) event.accepted = true
        else view.otherKey(event)
    }
    // Headings and the bar for the rows chosen lie over the rows: the row the keys are on is moved out from under them.
    function clearOfBars() {
        const row = currentItem
        if (!row || !activeFocus) return
        const over = headerItem && headerPositioning === ListView.OverlayHeader ? headerItem.height : 0
        const under = footerItem && footerItem.visible && footerPositioning === ListView.OverlayFooter ? footerItem.height : 0
        if (row.y < contentY + over) contentY = row.y - over
        else if (row.y + row.height > contentY + height - under) contentY = row.y + row.height - height + under
    }
    Connections {
        target: view.keyRole.length > 0 ? view.model : null
        ignoreUnknownSignals: true
        function onModelReset() { Qt.callLater(view.prune) }
    }
    readonly property bool menuFromKeyboard: menu.fromKeyboard
    RowMenu { id: menu; origin: view }

    // While several are chosen: how many, and what can be done with them, under the rows.
    footerPositioning: ListView.OverlayFooter
    footer: Rectangle {
        id: chosenBar
        z: 5
        width: view.width
        visible: view.many && view.manyDeeds !== null
        height: visible ? deeds.implicitHeight + 20 : 0
        color: Theme.panel
        // Where all of it would take more than two lines (a small window, longer words), what is done less often goes
        // under "More…": the bar must leave the rows their room.
        readonly property real whole: {
            let sum = howMany.implicitWidth + none.implicitWidth
            for (let i = 0; i < all.count; ++i) sum += (all.itemAt(i)?.implicitWidth ?? 0) + deeds.spacing
            return sum
        }
        readonly property bool brief: all.count > 4 && whole > 1.8 * deeds.width
        RowMenu { id: rest; ofButton: true }
        Rectangle { width: parent.width; height: 1; color: Theme.line }
        Flow {
            id: deeds
            x: 12
            y: 10
            width: parent.width - 24
            spacing: 8
            Label2 {
                id: howMany
                height: 32
                rightPadding: 8
                verticalAlignment: Text.AlignVCenter
                color: Theme.signal
                text: qsTr("%n track(s) chosen", "", view.chosenCount) + (view.chosenSeconds > 0 ? " · " + library.timeText(view.chosenSeconds) : "")
            }
            Repeater {
                id: all
                model: chosenBar.visible ? view.manyDeeds() : []
                TextButton {
                    id: deed
                    required property var modelData
                    required property int index
                    visible: index < 3 || !chosenBar.brief
                    text: modelData.text
                    enabledNow: modelData.enabled !== false
                    onClicked: modelData.act(deed)
                }
            }
            TextButton { id: more; visible: chosenBar.brief; text: qsTr("More…"); onClicked: rest.offer(view.manyDeeds().slice(3), more) }
            TextButton { id: none; text: qsTr("Choose none"); onClicked: view.chooseNone() }
        }
    }
}
