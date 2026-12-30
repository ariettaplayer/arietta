// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Dialogs
import QtQuick.Layouts

// Where the music is, the scan, the window and the desktop, and where the sound goes, in four
// parts, and which Arietta this is in a fifth (AboutPart.qml).
Item {
    id: page
    readonly property string heading: qsTr("Settings")
    // Which part is shown (General, Library, Output, Sound): kept, so that the part left is the part found again.
    property string tab: ["general", "library", "output", "sound", "about"].indexOf(playback.setting("settingsTab", "general")) >= 0 ? playback.setting("settingsTab", "general") : "general"
    onTabChanged: {
        playback.setSetting("settingsTab", tab)
        flick.contentY = 0
        blink.stop()
    }
    Component.onCompleted: {
        playback.listOutputs()
        otherPlayers = library.otherPlayers()
        ratingsUnread = library.ratingsUnread()
    }
    // Other players whose records are there, and whether one is being read or taken in.
    property var otherPlayers: []
    property int ratingsUnread: 0
    readonly property bool importBusy: library.playerImport.state === "reading" || library.playerImport.state === "taking"
    // How large the window's words are (main.cpp reads it at the start: QT_SCALE_FACTOR).
    property real textSize: playback.setting("textSize", 1.0)
    // A long track left in the middle goes on there when it is started again (library.h: going_on_from).
    property bool goOn: playback.setting("goOn", true)
    function setGoOn(on) {
        playback.setSetting("goOn", on)
        page.goOn = on
    }
    // Whether the computer stays awake while music plays (stay_awake.h).
    property bool stayAwake: playback.setting("stayAwake", true)
    function setStayAwake(on) {
        playback.setSetting("stayAwake", on)
        page.stayAwake = on
    }
    // The dither's hiss moved to where the ear hears least (dither.h).
    // Programs of the listener's own for the menus: [{ name, command }].
    property var tools: playback.setting("tools", []) || []
    function addServer() {
        if (servers.busy || serverAddress.text.trim().length === 0) return
        servers.add(serverAddress.text, serverUser.text, serverPassword.text)
        serverPassword.text = ""
    }
    function setTools(list) {
        playback.setSetting("tools", list)
        page.tools = list
    }
    property bool noiseShaping: playback.setting("noiseShaping", true)
    function setNoiseShaping(on) {
        playback.setSetting("noiseShaping", on)
        page.noiseShaping = on
    }
    readonly property real textSizeAtStart: textSizeInUse    // what this start of the program has (main.cpp)
    onTextSizeChanged: playback.setSetting("textSize", textSize)
    function contrast(more) {
        Theme.more = more
        playback.setSetting("contrast", more)
    }

    // Leave status, warnings and privacy information in view. Longer explanations are optional.
    property bool explanations: playback.setting("settingsExplanations", false)
    readonly property bool toNetworkPlayer: playback.outputKind === "network" || playback.outputKind === "cast"
    function toggleExplanations() {
        // Keep the nearest visible control in place as paragraphs above it change height.
        let anchor = null
        let distance = Infinity
        for (const part of column.children) {
            if (!part.visible || !part.searchPart) continue
            for (const item of part.children) {
                if (!item.visible || (item instanceof Label2 && !item.caps)) continue
                const y = item.mapToItem(flick, 0, 0).y
                if (Math.abs(y) < Math.abs(distance)) {
                    anchor = item
                    distance = y
                }
            }
        }
        explanations = !explanations
        playback.setSetting("settingsExplanations", explanations)
        Qt.callLater(() => {
            if (anchor?.visible)
                flick.contentY = Math.max(0, Math.min(anchor.mapToItem(column, 0, 0).y - distance, flick.contentHeight - flick.height))
        })
    }

    // Index the translated controls themselves. Never read a field's entered text.
    property var hits: []
    function showBackups() { reveal({ part: "library", target: backupHeading }) }
    function searchSettings() { settingsSearch.take() }
    function findSettings(query) {
        const words = query.trim().toLocaleLowerCase().split(/\s+/)
        const found = []
        // (A heading may say that its settings are not there for the output in use: `offered`.)
        function collect(item, part, section) {
            if (item.offered === false || section?.offered === false) return
            let label = ""
            if (item instanceof Label2 || item instanceof TextButton) label = item.text
            else if (item instanceof Choice) label = item.name
            else if (item instanceof Field && !item.secret) label = item.hint
            if (label && label.length <= 70 && words.every(w => label.toLocaleLowerCase().includes(w))
                    && !found.some(h => h.label === label && h.part === part)) {
                found.push({ label: label, part: part, target: item, section: section })
            }
            if (item instanceof TextButton || item instanceof Choice || item instanceof Field) return
            for (const child of item.children) {
                if (child instanceof Label2 && child.caps) section = child
                collect(child, part, section)
            }
        }
        if (words[0]) {
            for (const part of column.children)
                if (part.searchPart) collect(part, part.searchPart, null)
        }
        hits = found
    }
    function reveal(hit) {
        if (!hit) return
        tab = hit.part
        settingsSearch.text = ""
        blink.stop()
        Qt.callLater(() => {
            const target = hit.target?.visible ? hit.target : hit.section
            if (!target || !target.visible) return
            const top = target.mapToItem(column, 0, 0).y
            flick.contentY = Math.max(0, Math.min(top - 20, flick.contentHeight - flick.height))
            const control = Array.from(target.children).find(child => child.activeFocusOnTab && child.enabled)
            if (control) control.forceActiveFocus(Qt.TabFocusReason)
            else target.forceActiveFocus(Qt.TabFocusReason)
            marker.y = top - 4
            marker.height = target.height + 8
            blink.restart()
        })
    }
    FolderDialog { id: backupFolder; title: qsTr("Where should Arietta create the backup folder?"); onAccepted: profiles.backup(selectedFolder) }
    FolderDialog { id: restoreFolder; title: qsTr("Choose an Arietta backup folder"); onAccepted: profiles.inspect(selectedFolder) }
    FolderDialog {
        id: chooser
        title: qsTr("Where is your music?")
        onAccepted: library.addFolder(selectedFolder)
    }
    // Where a library folder that cannot be reached is now (it is looked at before anything changes).
    FolderDialog {
        id: elsewhere
        property string folder
        title: qsTr("Where is %1 now?").arg(folder)
        onAccepted: library.lookAtRelocation(folder, selectedFolder)
    }
    FileDialog {
        id: playerChooser
        title: qsTr("Another player's record")
        nameFilters: [qsTr("Records of players (*.db *.sql *.xml)"), qsTr("All files (*)")]
        onAccepted: library.lookAtPlayer(selectedFile)
    }
    FileDialog {
        id: presetChooser
        title: qsTr("A preset of Arietta's")
        nameFilters: [qsTr("Presets (*.arietta-preset)"), qsTr("All files (*)")]
        onAccepted: playback.importPreset(selectedFile)
    }
    FileDialog {
        id: presetWriter
        property string preset
        title: qsTr("Where should the preset “%1” be written?").arg(preset)
        fileMode: FileDialog.SaveFile
        defaultSuffix: "arietta-preset"
        nameFilters: [qsTr("Presets (*.arietta-preset)")]
        onAccepted: playback.exportPreset(preset, selectedFile)
    }
    FileDialog {
        id: eqChooser
        title: qsTr("An equaliser's profile")
        nameFilters: [qsTr("Profiles (*.txt)"), qsTr("All files (*)")]
        onAccepted: playback.importEq(selectedFile)
    }
    FileDialog {
        id: correctionChooser
        title: qsTr("The files of a correction filter")
        fileMode: FileDialog.OpenFiles
        nameFilters: [qsTr("Impulse responses (*.wav *.flac *.w64 *.aiff *.aif *.wv)"), qsTr("All files (*)")]
        onAccepted: playback.importCorrection(selectedFiles)
    }
    // Tabs, search and section navigation stay within reach even on the longest page.
    ColumnLayout {
        id: navigation
        anchors.top: parent.top
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.margins: Theme.edge
        anchors.rightMargin: 36
        spacing: 10
        // The settings in four parts and About, one shown at a time; the part last looked at is kept.
        Flow {
            Layout.fillWidth: true
            spacing: 8
            Repeater {
                model: [{ key: "general", name: qsTr("General") }, { key: "library", name: qsTr("Library") },
                        { key: "output", name: qsTr("Output") }, { key: "sound", name: qsTr("Sound") },
                        { key: "about", name: qsTr("About") }]
                TextButton {
                    choice: true
                    required property var modelData
                    text: modelData.name
                    role: Accessible.PageTab
                    lit: page.tab === modelData.key
                    onClicked: page.tab = modelData.key
                }
            }
        }

        RowLayout {
            Layout.fillWidth: true
            Layout.maximumWidth: 900
            spacing: 8
            Field {
                id: settingsSearch
                Layout.fillWidth: true
                hint: qsTr("Search settings")
                clearable: true
                onTextChanged: {
                    page.findSettings(text)
                    if (text.trim()) flick.contentY = 0
                }
                onAccepted: page.reveal(page.hits[0])
            }
            Choice {
                visible: page.tab !== "about"
                name: qsTr("Jump to section")
                prompt: name
                menuWidth: Math.min(420, navigation.width)
                lights: false
                options: {
                    const headings = page.tab === "output" ? [{ text: outputsHeading.text, value: outputsHeading }] : []
                    for (const part of column.children) {
                        if (part.searchPart !== page.tab) continue
                        for (const child of part.children) {
                            if (child instanceof Label2 && child.caps && child.visible)
                                headings.push({ text: child.text, value: child })
                        }
                    }
                    return headings
                }
                onChosen: target => page.reveal({ part: page.tab, target: target })
            }
            TextButton {
                visible: page.tab !== "about"
                choice: true
                lit: page.explanations
                text: qsTr("Explanations")
                onClicked: page.toggleExplanations()
            }
        }
    }

    Flickable {
        id: flick
        anchors.top: navigation.bottom
        anchors.left: navigation.left
        anchors.right: parent.right
        anchors.rightMargin: 24
        anchors.bottom: parent.bottom
        anchors.bottomMargin: 12
        anchors.topMargin: 8
        contentHeight: column.implicitHeight
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }
        Rectangle {
            id: marker
            width: flick.width - 12
            color: "transparent"
            border.color: Theme.signal
            visible: blink.running
            Timer { id: blink; interval: 2200 }
        }
    ColumnLayout {
        id: column
        width: flick.width - 12
        spacing: 12

        Label2 { visible: settingsSearch.text.trim().length > 0 && !page.hits.length; text: qsTr("No matching settings") }
        Repeater {
            model: page.hits
            TextButton {
                required property var modelData
                text: modelData.label
                Layout.maximumWidth: column.width
                onClicked: page.reveal(modelData)
            }
        }
        ColumnLayout {
            Layout.fillWidth: true
            spacing: 12
            Layout.minimumWidth: 0
            readonly property string searchPart: "general"
            visible: page.tab === searchPart
            // The window: its language, and how large its words are.
            Label2 {
                Layout.topMargin: 28
                text: qsTr("The window")
                caps: true
                font.pixelSize: Theme.normal
                color: Theme.paper
            }
            SettingRow {
                title: qsTr("Language")
                Choice {
                    name: qsTr("Language")
                    lights: false
                    options: [{ value: "", text: qsTr("As the system's (%1)").arg(languages.systemsName) }].concat(languages.offered.map(l => ({ value: l.code, text: l.name })))
                    value: languages.chosen
                    onChosen: value => languages.choose(value)
                }
            }
            SettingRow {
                title: qsTr("Text size")
                Repeater {
                    model: [{ word: qsTr("Usual"), scale: 1.0 }, { word: qsTr("A little larger"), scale: 1.15 }, { word: qsTr("Large"), scale: 1.3 }, { word: qsTr("Largest"), scale: 1.5 }]
                    TextButton {
                        choice: true
                        required property var modelData
                        text: modelData.word
                        lit: Math.abs(page.textSize - modelData.scale) < 0.01
                        onClicked: page.textSize = modelData.scale
                    }
                }
            }
            // Qt takes its scale when a program starts: the size chosen comes with a fresh start.
            RowLayout {
                visible: Math.abs(page.textSize - page.textSizeAtStart) > 0.01
                Layout.fillWidth: true
                spacing: 12
                Label2 {
                    Layout.fillWidth: true
                    Layout.maximumWidth: 640
                    font.pixelSize: Theme.normal
                    lineHeight: 1.2
                    wrapMode: Text.Wrap
                    text: textSizeBySystem ? qsTr("This system sets the size of every Qt program itself (QT_SCALE_FACTOR), and Arietta keeps to it.")
                          : qsTr("Arietta takes the new size when it starts again.") + (playback.playing ? " " + qsTr("The music stops; the queue and the place are kept.") : "")
                }
                TextButton {
                    visible: !textSizeBySystem
                    strong: true
                    text: qsTr("Start again now")
                    onClicked: desktop.startAgain()
                }
            }
            // The ground: the system's dark or light, or one of them always (Theme.qml).
            SettingRow {
                title: qsTr("Colours")
                TextButton { choice: true; text: qsTr("As the system's"); lit: ApplicationWindow.window?.themeChosen === "system"; onClicked: ApplicationWindow.window?.chooseTheme("system") }
                TextButton { choice: true; text: qsTr("Dark", "the colours of the window"); lit: ApplicationWindow.window?.themeChosen === "dark"; onClicked: ApplicationWindow.window?.chooseTheme("dark") }
                TextButton { choice: true; text: qsTr("Light", "the colours of the window"); lit: ApplicationWindow.window?.themeChosen === "light"; onClicked: ApplicationWindow.window?.chooseTheme("light") }
            }
            SettingRow {
                title: qsTr("Contrast")
                TextButton { choice: true; text: qsTr("Usual"); lit: !Theme.more; onClicked: page.contrast(false) }
                TextButton { choice: true; text: qsTr("More"); lit: Theme.more; onClicked: page.contrast(true) }
            }
            SettingRow {
                title: qsTr("List spacing")
                TextButton {
                    choice: true
                    text: qsTr("Comfortable")
                    lit: !Theme.compact
                    onClicked: { Theme.compact = false; playback.setSetting("compactRows", false) }
                }
                TextButton {
                    choice: true
                    text: qsTr("Compact")
                    lit: Theme.compact
                    onClicked: { Theme.compact = true; playback.setSetting("compactRows", true) }
                }
            }
            SettingRow {
                title: qsTr("Colour of the window")
                TextButton {
                    choice: true
                    text: qsTr("Plain")
                    lit: !Theme.artTint
                    onClicked: { Theme.artTint = false; playback.setSetting("artTint", false) }
                }
                TextButton {
                    choice: true
                    text: qsTr("Cover colour")
                    lit: Theme.artTint
                    onClicked: { Theme.artTint = true; playback.setSetting("artTint", true) }
                }
            }
            // The mini player (MiniPlayer.qml): shown in this window's place, and kept above the
            // other windows where a program may ask for that (desktop.h).
            SettingRow {
                title: qsTr("The mini player")
                TextButton { text: qsTr("Show it"); onClicked: desktop.mini = true }
            }
            SettingRow {
                title: qsTr("Above other windows")
                TextButton { choice: true; text: qsTr("Off"); lit: !desktop.miniAbove; onClicked: desktop.miniAbove = false }
                TextButton { choice: true; text: qsTr("On"); lit: desktop.miniAbove; enabledNow: desktop.abovePossible; onClicked: desktop.miniAbove = true }
            }
            Label2 {
                visible: page.explanations || !desktop.abovePossible
                Layout.fillWidth: true
                Layout.maximumWidth: 760
                font.pixelSize: Theme.normal
                lineHeight: 1.2
                wrapMode: Text.Wrap
                text: qsTr("A small window with what plays, its keys and the place in it, in place of this one: Ctrl+M or \"mini\" in the bar. Ctrl+M again, or closing it, brings this window back; Arietta starts in whichever of the two was shown last.")
                      + " " + (desktop.abovePossible ? qsTr("Kept above other windows, it stays in view while you work in another program.")
                               : qsTr("On this desktop a program cannot ask for its window to stay above the others (Wayland leaves that to the desktop itself): the desktop's own menu of the window has it (KDE Plasma: Alt+F3, More Actions, Keep Above Others; GNOME: Alt+Space, Always on Top)."))
            }

            // Arietta's manners on the desktop: all off until switched on.
            Label2 {
                Layout.topMargin: 28
                text: qsTr("On the desktop")
                caps: true
                font.pixelSize: Theme.normal
                color: Theme.paper
            }
            SettingRow {
                title: qsTr("A note when a track begins")
                TextButton { choice: true; text: qsTr("Off"); lit: !desktop.notes; onClicked: desktop.notes = false }
                TextButton { choice: true; text: qsTr("On"); lit: desktop.notes; enabledNow: desktop.notesPossible; onClicked: desktop.notes = true }
            }
            SettingRow {
                title: qsTr("An icon in the panel")
                TextButton { choice: true; text: qsTr("Off"); lit: !desktop.tray; onClicked: desktop.tray = false }
                TextButton { choice: true; text: qsTr("On"); lit: desktop.tray; onClicked: desktop.tray = true }
            }
            SettingRow {
                title: qsTr("When the window is closed")
                TextButton { choice: true; text: qsTr("Arietta ends"); lit: !desktop.keepRunning; onClicked: desktop.keepRunning = false }
                TextButton { choice: true; text: qsTr("The music plays on"); lit: desktop.keepRunning; onClicked: desktop.keepRunning = true }
            }
            Label2 {
                visible: page.explanations || (desktop.tray && !desktop.trayPossible)
                Layout.fillWidth: true
                Layout.maximumWidth: 760
                font.pixelSize: Theme.normal
                lineHeight: 1.2
                wrapMode: Text.Wrap
                text: (desktop.notes ? qsTr("When another track begins while you are in another window, or this one is closed or put away, the desktop shows its title, artist and picture for a few seconds. Not while this window is in front, where you see it anyway; the one note you got when you switched this on showed how they look. ")
                       : "")
                      + (desktop.tray ? (desktop.trayPossible ? qsTr("The icon: a click shows this window or puts it away, the middle button is play and pause, the right one has a menu. ")
                                         : qsTr("This desktop has no place for such an icon at the moment; it will appear when there is one. "))
                         : "")
                      + (desktop.keepRunning ? qsTr("A closed window comes back from the icon, from the desktop's media widget, or by starting Arietta again; \"Quit\" is in the icon's menu, and Ctrl+Q ends Arietta from this window.")
                         : qsTr("Started while it runs, Arietta does not open a second time: the window that is there comes to the front, and files opened from the file manager play in it."))
            }

            // Where a long track that was left in the middle begins when it is started again.
            Label2 { text: qsTr("Playing"); caps: true; color: Theme.paper; Layout.topMargin: 28; font.pixelSize: Theme.normal }
            SettingRow {
                title: qsTr("A long track left in the middle")
                TextButton { choice: true; text: qsTr("Begins again"); lit: !page.goOn; onClicked: page.setGoOn(false) }
                TextButton { choice: true; text: qsTr("Goes on where it was left"); lit: page.goOn; onClicked: page.setGoOn(true) }
            }
            Label2 {
                visible: page.explanations
                Layout.fillWidth: true
                Layout.maximumWidth: 760
                font.pixelSize: Theme.normal
                lineHeight: 1.2
                wrapMode: Text.Wrap
                text: page.goOn ? qsTr("A track of twenty minutes or more (five for an audiobook, a podcast or speech) that you left more than half a minute from either end goes on where you left it when you start it yourself again; not when it comes up after the track before it. \"Previous\" takes it back to its beginning.")
                      : qsTr("Every track begins at its beginning.")
            }
            SettingRow {
                title: qsTr("The computer while music plays")
                TextButton { choice: true; text: qsTr("May go to sleep"); lit: !page.stayAwake; onClicked: page.setStayAwake(false) }
                TextButton { choice: true; text: qsTr("Stays awake"); lit: page.stayAwake; onClicked: page.setStayAwake(true) }
            }
            Label2 {
                visible: page.explanations
                Layout.fillWidth: true
                Layout.maximumWidth: 760
                font.pixelSize: Theme.normal
                lineHeight: 1.2
                wrapMode: Text.Wrap
                text: page.stayAwake ? qsTr("The computer does not go to sleep by itself in the middle of an album. The screen still turns off as you have set it, and you can put the computer to sleep yourself at any time. Paused or at the end of the queue, it goes to sleep as usual.")
                      : qsTr("The computer goes to sleep when your system says so, also while music plays.")
            }

            // A newer Arietta said (release_watch.h): nobody is asked unless switched on or "Look now" is pressed.
            Label2 { text: qsTr("New releases"); caps: true; color: Theme.paper; Layout.topMargin: 28; font.pixelSize: Theme.normal }
            SettingRow {
                visible: !releases.store
                title: qsTr("Say when a newer Arietta is out")
                TextButton { choice: true; text: qsTr("Off"); lit: !releases.on; onClicked: releases.on = false }
                TextButton { choice: true; text: qsTr("On"); lit: releases.on; onClicked: releases.on = true }
                TextButton { text: qsTr("Look now"); enabledNow: !releases.busy; onClicked: if (enabledNow) releases.lookNow() }
            }
            Label2 {
                Layout.fillWidth: true
                Layout.maximumWidth: 760
                font.pixelSize: Theme.normal
                lineHeight: 1.2
                wrapMode: Text.Wrap
                text: releases.store ? qsTr("This Arietta comes from the Microsoft Store, which brings newer ones by itself.")
                      : releases.newer.length > 0
                      ? qsTr("Arietta %1 is out (this is %2): its page says what is new and has the files.").arg(releases.newer).arg(releases.own)
                        + (releases.flatpak ? " " + qsTr("Installed from Arietta's own Flatpak repository, it comes with the updates of your other Flatpaks.") : "")
                      : releases.on ? qsTr("Arietta asks GitHub once a day whether a newer release is out, and says so here and in the bar. It sends nothing but its name and version, and downloads nothing.")
                      : qsTr("Off: nobody is asked. On, Arietta asks GitHub once a day whether a newer release is out, and says so here and in the bar; it sends nothing but its name and version, and downloads nothing. \"Look now\" asks once.")
            }
            Flow {
                Layout.fillWidth: true
                spacing: 8
                visible: !releases.store && releases.newer.length > 0
                TextButton { text: qsTr("Its page"); onClicked: Qt.openUrlExternally(releases.page) }
            }
            Label2 {
                visible: releases.said.length > 0
                Layout.fillWidth: true
                Layout.maximumWidth: 760
                font.pixelSize: Theme.normal
                lineHeight: 1.2
                wrapMode: Text.Wrap
                text: releases.said
                color: releases.failed ? Theme.signal : Theme.dim
            }

            // Arietta from a phone: a page in the phone's browser that shows what plays and tells this Arietta what to do.
            Label2 { text: qsTr("Remote control: from a phone"); caps: true; color: Theme.paper; Layout.topMargin: 28; font.pixelSize: Theme.normal }
            Flow {
                Layout.fillWidth: true
                spacing: 8
                TextButton { choice: true; text: qsTr("Off"); lit: !remote.on; onClicked: remote.on = false }
                TextButton { choice: true; text: qsTr("On"); lit: remote.on; onClicked: remote.on = true }
            }
            Label2 {
                Layout.fillWidth: true
                Layout.maximumWidth: 760
                font.pixelSize: Theme.normal
                lineHeight: 1.2
                wrapMode: Text.Wrap
                text: !remote.on ? qsTr("Off: nothing of Arietta can be reached from the network. On, a phone on the same network shows what plays and the library in its browser and is the remote: the music is played here, by this Arietta, to the output chosen (a player on the network too).")
                      : remote.problem.length > 0 ? remote.problem
                      : remote.addresses.length === 0 ? qsTr("This computer is on no network a phone could come from.")
                      : qsTr("On the phone, open %1 in the browser (the phone must be on the same network), and type these figures there when it asks:").arg(remote.addresses.join("  " + qsTr("or") + "  "))
            }
            RowLayout {
                visible: remote.on && remote.addresses.length > 0
                Layout.fillWidth: true
                spacing: 14
                Text {
                    textFormat: Text.PlainText
                    text: remote.code
                    color: Theme.paper
                    font.family: Theme.face
                    font.pixelSize: Theme.huge
                    font.letterSpacing: 4
                }
                Flow {
                    Layout.fillWidth: true
                    spacing: 8
                    TextButton { text: qsTr("Other figures"); onClicked: remote.newCode() }
                    TextButton {
                        text: qsTr("Forget the %n phone(s) that were let in", "", remote.phones)
                        visible: remote.phones > 0
                        onClicked: remote.forgetPhones()
                    }
                }
            }
            // The same as a code for the phone's camera: the address with the figures behind it.
            RowLayout {
                visible: remote.on && remote.qr.length > 0
                spacing: 18
                Canvas {
                    id: qrPicture
                    readonly property var rows: remote.qr
                    readonly property int modules: rows.length + 8          // with the four light modules around it a reader needs
                    readonly property int cell: Math.max(2, Math.floor(200 / Math.max(1, modules)))
                    Layout.preferredWidth: cell * modules
                    Layout.preferredHeight: cell * modules
                    onRowsChanged: requestPaint()
                    onPaint: {
                        const c = getContext("2d")
                        // (Dark on light in both looks: many readers do not find an inverted code.)
                        c.fillStyle = "#FFFFFF"
                        c.fillRect(0, 0, width, height)
                        c.fillStyle = "#000000"
                        for (let y = 0; y < rows.length; ++y)
                            for (let x = 0; x < rows[y].length; ++x)
                                if (rows[y][x] === "1") c.fillRect((x + 4) * cell, (y + 4) * cell, cell, cell)
                    }
                    Accessible.role: Accessible.Graphic
                    Accessible.name: qsTr("A code for the phone's camera, which opens the page and lets the phone in")
                }
                Label2 {
                    Layout.fillWidth: true
                    Layout.maximumWidth: 420
                    font.pixelSize: Theme.normal
                    lineHeight: 1.2
                    wrapMode: Text.Wrap
                    text: qsTr("Or point the phone's camera at this code: it opens the page with the figures, and the phone is let in.")
                }
            }
            Label2 {
                visible: remote.on
                Layout.fillWidth: true
                Layout.maximumWidth: 760
                font.pixelSize: Theme.normal
                lineHeight: 1.2
                wrapMode: Text.Wrap
                text: qsTr("A phone is let in once and keeps a key from then on; the figures change with every phone. It is the same port as for players on the network (19870), so the same line for a firewall lets phones in. The page is plain HTTP and for your own network only: who comes from elsewhere is turned away. Put on the phone's home screen (\u201cAdd to Home screen\u201d in its browser), the page opens as an app of its own; on an iPhone it then asks for figures once more.")
            }

            // What was listened to, to the listener's own ListenBrainz account: nothing until a token is given.
            Label2 { text: qsTr("ListenBrainz"); caps: true; color: Theme.paper; Layout.topMargin: 28; font.pixelSize: Theme.normal }
            Label2 {
                Layout.fillWidth: true
                Layout.maximumWidth: 760
                font.pixelSize: Theme.normal
                lineHeight: 1.2
                wrapMode: Text.Wrap
                text: listenbrainz.on
                      ? (listenbrainz.user.length > 0 ? qsTr("What you listen to goes to the account of %1 at listenbrainz.org: a track once half of it or four minutes were heard, with its names, its length and the catalogue's ids its tags hold. Radio is not sent.").arg(listenbrainz.user)
                                                      : qsTr("What you listen to goes to your account at listenbrainz.org: a track once half of it or four minutes were heard, with its names, its length and the catalogue's ids its tags hold. Radio is not sent."))
                        + (listenbrainz.waiting > 0 ? " " + qsTr("%n listen(s) wait to be sent.", "", listenbrainz.waiting) : "")
                      : qsTr("Off: nothing is sent. With your token from listenbrainz.org (Settings, User token), what you listen to goes to your own account there, for your statistics and its recommendations: a track once half of it or four minutes were heard. What is heard while the computer is offline is sent later.")
            }
            Flow {
                Layout.fillWidth: true
                spacing: 8
                // Also where the token kept is no longer taken: what waits goes with another of the same account.
                visible: !listenbrainz.on || listenbrainz.connectAgain
                Field {
                    id: tokenField
                    least: 360
                    hint: qsTr("your user token")
                    onAccepted: listenbrainz.connectWith(text)
                    // One that was taken does not stand there where another is asked for later.
                    Connections {
                        target: listenbrainz
                        function onChanged() { if (listenbrainz.on && !listenbrainz.connectAgain) tokenField.text = "" }
                    }
                }
                TextButton {
                    text: qsTr("Connect")
                    enabledNow: !listenbrainz.busy && tokenField.text.length > 0
                    onClicked: if (enabledNow) listenbrainz.connectWith(tokenField.text)
                }
            }
            Flow {
                Layout.fillWidth: true
                spacing: 8
                visible: listenbrainz.on
                TextButton {
                    text: qsTr("Disconnect")
                    onClicked: {
                        tokenField.text = ""
                        listenbrainz.forget()
                    }
                }
            }
            Label2 {
                visible: listenbrainz.said.length > 0
                Layout.fillWidth: true
                Layout.maximumWidth: 760
                font.pixelSize: Theme.normal
                lineHeight: 1.2
                wrapMode: Text.Wrap
                text: listenbrainz.said
                color: listenbrainz.failed ? Theme.signal : Theme.dim
            }

            // What was listened to, scrobbled to the listener's own Last.fm account (lastfm.h).
            Label2 { text: qsTr("Last.fm"); caps: true; color: Theme.paper; Layout.topMargin: 28; font.pixelSize: Theme.normal }
            Label2 {
                Layout.fillWidth: true
                Layout.maximumWidth: 760
                font.pixelSize: Theme.normal
                lineHeight: 1.2
                wrapMode: Text.Wrap
                text: !lastfm.available
                      ? qsTr("This build of Arietta has no Last.fm key, so it cannot scrobble. The releases from Arietta's website have one.")
                      : lastfm.on
                        ? (lastfm.user.length > 0 ? qsTr("What you listen to is scrobbled to the account of %1 at last.fm: a track longer than 30 seconds once half of it or four minutes were heard. Radio is not sent.").arg(lastfm.user)
                                                  : qsTr("What you listen to is scrobbled to your account at last.fm: a track longer than 30 seconds once half of it or four minutes were heard. Radio is not sent."))
                          + (lastfm.waiting > 0 ? " " + qsTr("%n scrobble(s) wait to be sent.", "", lastfm.waiting) : "")
                        : qsTr("Off: nothing is sent. Connect, and your browser opens Last.fm, where you allow Arietta; from then on what you listen to is scrobbled to your account there. What is heard while the computer is offline is sent later.")
            }
            Flow {
                Layout.fillWidth: true
                spacing: 8
                visible: lastfm.available
                TextButton {
                    visible: (!lastfm.on || lastfm.connectAgain) && !lastfm.waitingForYou
                    text: qsTr("Connect to Last.fm")
                    onClicked: lastfm.connectAccount()
                }
                TextButton {
                    visible: lastfm.waitingForYou
                    text: qsTr("Stop waiting")
                    name: qsTr("Stop waiting for Last.fm")
                    onClicked: lastfm.stopWaiting()
                }
                TextButton {
                    visible: lastfm.on
                    text: qsTr("Disconnect")
                    name: qsTr("Disconnect from Last.fm")
                    onClicked: lastfm.forget()
                }
            }
            Label2 {
                visible: lastfm.said.length > 0
                Layout.fillWidth: true
                Layout.maximumWidth: 760
                font.pixelSize: Theme.normal
                lineHeight: 1.2
                wrapMode: Text.Wrap
                text: lastfm.said
                color: lastfm.failed ? Theme.signal : Theme.dim
            }
            // Programs of the listener's own in the menus of tracks and albums (tools.h).
            Label2 { text: qsTr("Open with: programs in the menus"); caps: true; color: Theme.paper; Layout.topMargin: 28; font.pixelSize: Theme.normal }
            Label2 {
                visible: page.explanations
                Layout.fillWidth: true
                Layout.maximumWidth: 760
                font.pixelSize: Theme.normal
                lineHeight: 1.2
                wrapMode: Text.Wrap
                text: qsTr("A program named here is in the menu of every track and album (\"Open in …\"): a tag editor, a program that shows the sound's spectrum, one of your own. In its command, %f is the file (of an album, its first), %F every file, %d the folder; a command that names none gets the files at its end. Quotes keep spaces in a word. It is run directly, never through a shell.")
            }
            Framed {
                shown: page.tools.length > 0
                Repeater {
                    model: page.tools
                    FramedRow {
                        id: toolRow
                        required property var modelData
                        required property int index
                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 8
                            Label2 { text: toolRow.modelData.name; Layout.preferredWidth: 180; color: Theme.paper; font.pixelSize: Theme.normal; elide: Text.ElideRight }
                            Label2 { text: toolRow.modelData.command; color: Theme.dim; Layout.fillWidth: true; elide: Text.ElideRight }
                            TextButton {
                                text: qsTr("Remove")
                                name: qsTr("Remove %1 from the menus").arg(toolRow.modelData.name)
                                onClicked: {
                                    const list = page.tools.slice()
                                    list.splice(toolRow.index, 1)
                                    page.setTools(list)
                                }
                            }
                        }
                    }
                }
            }
            Flow {
                Layout.fillWidth: true
                spacing: 8
                Field {
                    id: toolName
                    least: 180
                    hint: qsTr("its name in the menu")
                }
                Field {
                    id: toolCommand
                    least: 420
                    hint: qsTr("its command, such as: kid3 %F")
                    onAccepted: toolAdd.add()
                }
                TextButton {
                    id: toolAdd
                    text: qsTr("Add")
                    enabledNow: toolName.text.trim().length > 0 && toolCommand.text.trim().length > 0
                    onClicked: add()
                    function add() {
                        if (!enabledNow) return
                        page.setTools(page.tools.concat([{ name: toolName.text.trim(), command: toolCommand.text.trim() }]))
                        toolName.text = ""
                        toolCommand.text = ""
                    }
                }
            }
            // The keys of the window, for those who look for them here (the README has the same).
            Label2 { text: qsTr("Keys"); caps: true; color: Theme.paper; Layout.topMargin: 28; font.pixelSize: Theme.normal }
            Repeater {
                model: [
                    [qsTr("Space"), qsTr("play and pause")],
                    [qsTr("Ctrl+Left, Ctrl+Right"), qsTr("previous and next track")],
                    [qsTr("Shift+Left, Shift+Right"), qsTr("ten seconds back and on")],
                    [qsTr("Ctrl+Up, Ctrl+Down"), qsTr("louder and quieter, by 3 dB")],
                    [qsTr("Ctrl+Shift+Down"), qsTr("silent, and the sound back")],
                    [qsTr("[, ]"), qsTr("slower and faster, the pitch kept")],
                    [qsTr("="), qsTr("as recorded, and back to the speed and pitch set")],
                    [qsTr("Ctrl+S"), qsTr("shuffle: tracks, albums, off")],
                    [qsTr("Ctrl+R"), qsTr("repeat: queue, track, off")],
                    [qsTr("Ctrl+1 to Ctrl+5, Ctrl+0"), qsTr("rate what plays; Ctrl+0 takes the rating away")],
                    [qsTr("Ctrl+F, /"), qsTr("search")],
                    [qsTr("K"), qsTr("in Visuals: calm pictures, or lively ones that may flash")],
                    [qsTr("Ctrl+M"), qsTr("the mini player in place of this window, and back")],
                    [qsTr("Escape, Alt+Left"), qsTr("back")],
                    [qsTr("Ctrl+click, Shift+click, Shift+arrows, Ctrl+A"), qsTr("several tracks of a list chosen; Escape, none; Ctrl+Space, one more or less")],
                    [qsTr("Tab, arrows, Enter"), qsTr("everything else; the Menu key or Shift+F10 opens a row's menu")],
                    [qsTr("Ctrl+Q"), qsTr("quit")]
                ]
                RowLayout {
                    required property var modelData
                    Layout.fillWidth: true
                    spacing: 8
                    Label2 { text: modelData[0]; Layout.preferredWidth: 260; Layout.alignment: Qt.AlignTop; Layout.topMargin: 2; wrapMode: Text.Wrap; elide: Text.ElideNone }
                    Label2 { text: modelData[1]; color: Theme.dim; Layout.fillWidth: true; Layout.maximumWidth: 600; wrapMode: Text.Wrap; font.pixelSize: Theme.normal; lineHeight: 1.2 }
                }
            }
        }

        ColumnLayout {
            Layout.fillWidth: true
            spacing: 12
            Layout.minimumWidth: 0
            readonly property string searchPart: "library"
            visible: page.tab === searchPart
            Label2 { text: qsTr("Folders with music"); caps: true; color: Theme.paper; Layout.topMargin: 28; font.pixelSize: Theme.normal }
            Label2 {
                visible: library.folders.length === 0
                text: qsTr("None yet. Your files are only read, never changed.")
            }
            Framed {
                shown: library.folders.length > 0
                Repeater {
                    model: library.folders
                    FramedRow {
                        id: folderRow
                        required property string modelData
                        // Taking a folder out takes everything known of its tracks with it, for good:
                        // a second press within a few seconds, after saying what goes.
                        property int tracks: 0
                        // The last scan could not reach it: perhaps it is elsewhere now.
                        readonly property bool away: (library.issues.unreachableFolders || []).indexOf(modelData) >= 0
                        readonly property var moving: library.relocation.folder === modelData ? library.relocation : null
                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 12
                            Text {
                                textFormat: Text.PlainText
                                Layout.fillWidth: true
                                text: folderRow.modelData
                                color: Theme.paper
                                font.pixelSize: Theme.normal
                                elide: Text.ElideMiddle
                            }
                            TextButton {
                                visible: folderRow.away
                                text: qsTr("Find it elsewhere")
                                name: qsTr("Find %1 elsewhere").arg(folderRow.modelData)
                                enabledNow: !library.scanning
                                onClicked: {
                                    elsewhere.folder = folderRow.modelData
                                    elsewhere.open()
                                }
                            }
                            SureButton {
                                id: takeOut
                                text: sure ? qsTr("Really take it out?") : qsTr("Take out")
                                name: sure ? text : qsTr("Take out %1").arg(folderRow.modelData)
                                what: folderRow.modelData
                                enabledNow: !library.scanning
                                onAsked: folderRow.tracks = library.tracksUnder(folderRow.modelData)
                                onConfirmed: library.removeFolder(folderRow.modelData)
                            }
                        }
                        Label2 {
                            visible: takeOut.sure
                            Layout.fillWidth: true
                            font.pixelSize: Theme.normal
                            lineHeight: 1.2
                            wrapMode: Text.WordWrap
                            text: qsTr("Ratings, play counts and corrected names of its %n track(s) go with it.", "", folderRow.tracks)
                            color: Theme.signal
                        }
                        // What was found at the place chosen for it, before anything changes.
                        ColumnLayout {
                            visible: folderRow.moving !== null
                            Layout.fillWidth: true
                            Layout.leftMargin: 16
                            spacing: 6
                            Label2 {
                                Layout.fillWidth: true
                                Layout.maximumWidth: 760
                                font.pixelSize: Theme.normal
                                lineHeight: 1.2
                                wrapMode: Text.Wrap
                                color: Theme.paper
                                text: {
                                    const m = folderRow.moving
                                    if (!m) return ""
                                    if (m.state === "looking") return qsTr("Looking at %1 for the files of this folder\u2026").arg(m.to)
                                    if (m.state === "taken") return qsTr("%1 is a library folder already.").arg(m.to)
                                    if (m.state === "failed") return qsTr("It could not be looked at: %1").arg(m.why)
                                    return qsTr("%2 of %n files match in %1.", "", m.known).arg(m.to).arg(m.there)
                                        + (m.reread > 0 ? " " + qsTr("Arietta will reread %n changed or unverified file(s). Ratings and edits stay with each file path.", "", m.reread) : "")
                                        + (m.notThere > 0 ? " " + qsTr("%n are not there, and count as gone (forgotten after 30 days unless found).", "", m.notThere) : "")
                                }
                            }
                            Label2 {
                                visible: folderRow.moving !== null && folderRow.moving.state === "ready" && folderRow.moving.notThere > 0
                                Layout.fillWidth: true
                                font.pixelSize: Theme.normal
                                wrapMode: Text.Wrap
                                text: folderRow.moving && folderRow.moving.notThereFirst ? qsTr("Not there, for instance: %1").arg(folderRow.moving.notThereFirst.slice(0, 5).join(", ")) : ""
                            }
                            Flow {
                                Layout.fillWidth: true
                                spacing: 8
                                TextButton {
                                    visible: folderRow.moving !== null && folderRow.moving.state === "ready" && folderRow.moving.there + folderRow.moving.reread > 0
                                    text: qsTr("Use this place")
                                    name: qsTr("Look for %1 at %2 from now on").arg(folderRow.modelData).arg(folderRow.moving ? folderRow.moving.to : "")
                                    strong: true
                                    enabledNow: !library.scanning
                                    onClicked: library.relocate()
                                }
                                TextButton {
                                    text: qsTr("Leave it")
                                    name: qsTr("Leave %1 where it was").arg(folderRow.modelData)
                                    onClicked: library.forgetRelocation()
                                }
                            }
                        }
                    }
                }
            }
            Flow {
                Layout.fillWidth: true
                Layout.topMargin: 6
                spacing: 8
                TextButton { text: qsTr("Add a folder"); strong: true; onClicked: chooser.open() }
                TextButton { text: qsTr("Scan again"); enabledNow: !library.scanning && library.folders.length > 0; onClicked: library.rescan() }
            }
            Label2 {
                Layout.fillWidth: true
                Layout.maximumWidth: 760
                Layout.topMargin: 6
                text: library.scanText
                color: library.scanning ? Theme.signal : Theme.dim
                font.pixelSize: Theme.normal
                lineHeight: 1.2
                wrapMode: Text.Wrap
            }
            Label2 {
                Layout.fillWidth: true
                Layout.maximumWidth: 760
                visible: text.length > 0
                text: library.watchText
                font.pixelSize: Theme.normal
                lineHeight: 1.2
                wrapMode: Text.Wrap
            }
            Label2 {
                Layout.topMargin: 28
                text: qsTr("The library")
                caps: true
                font.pixelSize: Theme.normal
                color: Theme.paper
            }
            Label2 { Layout.fillWidth: true; wrapMode: Text.Wrap; text: library.empty ? qsTr("Nothing in it yet") : library.summary; color: Theme.paper }

            // Opening the list is local. Fetching covers needs a separate, explicit choice.
            Label2 {
                visible: library.issues.any
                text: qsTr("Needs a look")
                caps: true
                font.pixelSize: Theme.normal
                color: Theme.paper
                Layout.topMargin: 28
            }
            RowLayout {
                visible: lookup.pictureProgress.length > 0
                Layout.fillWidth: true
                Layout.maximumWidth: 760
                Label2 {
                    text: lookup.pictureProgress
                    Layout.fillWidth: true
                    font.pixelSize: Theme.normal
                    wrapMode: Text.Wrap
                }
                TextButton {
                    text: lookup.fetchingPictures ? qsTr("Stop fetching") : qsTr("Done")
                    onClicked: lookup.stopPictures()
                }
            }

            Framed {
                shown: library.issues.any === true
                Repeater {
                    model: ["unreachable", "gone", "unreadable", "noPicture"]
                    FramedRow {
                        id: issue
                        required property string modelData
                        readonly property int count: library.issues[modelData] || 0
                        readonly property string words: modelData === "unreachable"
                            ? qsTr("%n library folder(s) could not be reached or read at the last scan. What the library knows in them is kept as it was until they are back.", "", count)
                            : modelData === "gone"
                            ? qsTr("%n file(s) were not found at the last scan. Each is forgotten with its ratings and plays 30 days after it went, unless it is found again or its folder is still there and empty, as that of a disk that is not mounted.", "", count)
                            : modelData === "unreadable"
                            ? qsTr("%n file(s) could not be read.", "", count)
                            : qsTr("%n album(s) have no picture, in their files or beside them. On an album's page, \u201cEdit tags\u201d and \u201cLook it up\u201d find one online when you ask.", "", count)
                        property bool open: false
                        property var rows: []
                        function look() { rows = open ? library.issueList(modelData) : [] }
                        visible: count > 0
                        onOpenChanged: look()
                        Connections {
                            target: library
                            function onIssuesChanged() { if (issue.open) issue.look() }
                        }
                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 12
                            Label2 {
                                Layout.fillWidth: true
                                Layout.maximumWidth: 760
                                text: issue.words
                                font.pixelSize: Theme.normal
                                lineHeight: 1.2
                                wrapMode: Text.Wrap
                            }
                            Item { Layout.fillWidth: true }
                            TextButton {
                                text: issue.open ? qsTr("Hide") : qsTr("Show them")
                                name: (issue.open ? qsTr("Hide these: %1") : qsTr("Show these: %1")).arg(issue.words)
                                onClicked: issue.open = !issue.open
                            }
                        }
                        ColumnLayout {
                            visible: issue.modelData === "noPicture" && !lookup.fetchingPictures
                            Layout.fillWidth: true
                            Layout.maximumWidth: 760
                            spacing: 8
                            property bool confirm: false
                            id: batch
                            TextButton {
                                visible: !batch.confirm
                                text: qsTr("Fetch all missing pictures")
                                enabledNow: !library.scanning
                                onClicked: batch.confirm = true
                            }
                            Label2 {
                                visible: batch.confirm
                                Layout.fillWidth: true
                                font.pixelSize: Theme.normal
                                wrapMode: Text.Wrap
                                text: qsTr("Send the album titles and artists to MusicBrainz? Arietta will fetch covers from the Cover Art Archive for close matches only. Existing pictures and music files stay unchanged.")
                            }
                            Flow {
                                Layout.fillWidth: true
                                spacing: 8
                                visible: batch.confirm
                                TextButton {
                                    text: qsTr("Fetch pictures")
                                    strong: true
                                    enabledNow: !library.scanning
                                    onClicked: { batch.confirm = false; lookup.fetchMissingPictures() }
                                }
                                TextButton { text: qsTr("Cancel"); onClicked: batch.confirm = false }
                            }
                        }
                        Repeater {
                            model: issue.rows
                            Rectangle {
                                id: issueRow
                                required property var modelData
                                required property int index
                                Layout.fillWidth: true
                                Layout.maximumWidth: 900
                                Layout.leftMargin: 16
                                implicitHeight: issueContents.implicitHeight + 8
                                color: over.hovered ? Theme.raised : index % 2 ? Theme.panel : "transparent"
                                HoverHandler { id: over }
                                RowLayout {
                                    id: issueContents
                                    anchors.fill: parent
                                    anchors.margins: 4
                                    spacing: 12
                                    TextButton {
                                        visible: issueRow.modelData.file === true
                                        text: qsTr("Show the file")
                                        name: qsTr("Show %1 in its folder").arg(issueRow.modelData.place || "")
                                        onClicked: library.showPath(issueRow.modelData.place)
                                    }
                                    TextButton {
                                        visible: issueRow.modelData.albumId !== undefined
                                        text: qsTr("Open")
                                        name: qsTr("Open %1").arg(issueRow.modelData.place || "")
                                        onClicked: window.openAlbum(issueRow.modelData.albumId)
                                    }
                                    ColumnLayout {
                                        Layout.fillWidth: true
                                        spacing: 0
                                        Text {
                                            textFormat: Text.PlainText
                                            Layout.fillWidth: true
                                            text: issueRow.modelData.more !== undefined ? qsTr("and %n more", "", issueRow.modelData.more) : issueRow.modelData.place
                                            color: issueRow.modelData.more !== undefined ? Theme.dim : Theme.paper
                                            font.pixelSize: Theme.normal
                                            elide: Text.ElideMiddle
                                        }
                                        Label2 {
                                            visible: text.length > 0
                                            Layout.fillWidth: true
                                            text: issueRow.modelData.why || ""
                                            font.pixelSize: Theme.normal
                                            wrapMode: Text.Wrap
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
            }

            Label2 { id: backupHeading; text: qsTr("Backup and restore"); caps: true; color: Theme.paper; Layout.topMargin: 20; font.pixelSize: Theme.normal }
            ColumnLayout {
                id: copies
                Layout.maximumWidth: column.width
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                readonly property var info: profiles.status
                readonly property string stage: info.stage || ""
                readonly property bool busy: info.busy === true
                property bool undo: false
                property bool first: false                 // not the one before, but the one before all
                Label2 {
                    Layout.fillWidth: true
                    wrapMode: Text.WrapAnywhere
                    Layout.minimumWidth: 0
                    text: qsTr("Current library: %1").arg(profiles.current)
                    color: Theme.dim
                }
                Label2 {
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    font.pixelSize: Theme.normal
                    lineHeight: 1.2
                    text: qsTr("Back up the library, queue, portable preferences, pictures, lyrics and filters. Keep music files separately. Sign-ins and output permissions are excluded. Saved URLs and listening history are private.")
                }
                Flow {
                    Layout.fillWidth: true
                    spacing: 8
                    visible: !copies.busy && !copies.undo && copies.stage !== "preview" && copies.stage !== "restored"
                    TextButton {
                        text: qsTr("Back up…")
                        enabledNow: !library.scanning
                        onClicked: backupFolder.open()
                    }
                    TextButton { text: qsTr("Restore from backup…"); onClicked: restoreFolder.open() }
                    TextButton {
                        visible: profiles.canUndo
                        text: qsTr("Previous profile…")
                        onClicked: { copies.first = false; copies.undo = true }
                    }
                    TextButton {
                        visible: profiles.canGoToFirst
                        text: qsTr("Your first library…")
                        onClicked: { copies.first = true; copies.undo = true }
                    }
                }
                Label2 {
                    Layout.fillWidth: true
                    visible: text.length > 0
                    wrapMode: Text.Wrap
                    text: {
                        const s = copies.info
                        if (copies.undo && copies.first) return qsTr("Restart with the library you had before any backup was restored? The current profile will stay on disk.")
                        if (copies.undo) return qsTr("Restart with the previous profile? The current profile will stay on disk.")
                        if (copies.busy) return qsTr("Working… Keep Arietta open until this finishes.")
                        if (copies.stage === "failed") return qsTr("Could not finish: %1").arg(s.reason)
                        if (copies.stage === "saved") return qsTr("Backup saved in %1").arg(s.path)
                        if (copies.stage === "restored") return qsTr("Verified copy ready in %1. Restart to use it. You can switch back here.").arg(s.path)
                        if (copies.stage !== "preview") return ""
                        return qsTr("Verified backup: %1").arg(s.path) + "\n"
                            + qsTr("Tracks: %1 · Playlists: %2 · Listens: %3 · Edits: %4 · Queued: %5 · Assets: %6")
                              .arg(s.tracks).arg(s.playlists).arg(s.listens).arg(s.track_edits).arg(s.queue).arg(s.assets)
                            + "\n" + s.folders.join("\n") + "\n"
                            + qsTr("Restore into a new profile. Your current library stays intact. For a moved music folder, use Find it elsewhere after the first scan.")
                    }
                }
                Flow {
                    Layout.fillWidth: true
                    spacing: 8
                    visible: copies.undo || copies.stage === "preview" || copies.stage === "restored"
                    TextButton {
                        strong: true
                        text: !copies.undo && copies.stage === "preview" ? qsTr("Restore a copy") : qsTr("Switch and restart")
                        enabledNow: !library.scanning && !copies.busy
                        onClicked: {
                            if (!copies.undo && copies.stage === "preview") profiles.restore()
                            else if (copies.undo && copies.first ? profiles.switchToFirst() : profiles.switchProfile(copies.undo)) desktop.startAgain()
                            else copies.undo = false
                        }
                    }
                    TextButton { text: qsTr("Cancel"); onClicked: { copies.undo = false; profiles.cancel() } }
                }
            }
            // Servers of the listener's own (servers.h): asked only once added.
            Label2 { text: qsTr("Servers of your own"); caps: true; color: Theme.paper; Layout.topMargin: 28; font.pixelSize: Theme.normal }
            Label2 {
                Layout.fillWidth: true
                Layout.maximumWidth: 760
                font.pixelSize: Theme.normal
                lineHeight: 1.2
                wrapMode: Text.Wrap
                text: qsTr("Music on a server of your own, Jellyfin or one that speaks the Subsonic API (Navidrome, Gonic, Airsonic, Ampache and others), shown under \u201cServer\u201d beside the library and played as the files it holds, untranscoded. Arietta asks the server for what you look at and play, and tells it what was heard so that it counts the plays. Your password is not kept, only the token the server gives or one made from the password (unless a Subsonic server takes no tokens; then the password has to be kept).")
            }
            Framed {
                shown: servers.kept.count > 0
                Repeater {
                    model: servers.kept
                    FramedRow {
                        id: serverRow
                        required property string key
                        required property string name
                        required property string address
                        required property string user
                        Flow {
                            id: serverParts
                            Layout.fillWidth: true
                            spacing: 8
                            Label2 { text: serverRow.name; width: Math.min(180, serverParts.width); height: 34; verticalAlignment: Text.AlignVCenter; elide: Text.ElideRight; color: Theme.paper }
                            Label2 { text: qsTr("%1 as %2").arg(serverRow.address).arg(serverRow.user); color: Theme.dim; width: Math.min(420, serverParts.width); height: 34; verticalAlignment: Text.AlignVCenter; elide: Text.ElideMiddle }
                            TextButton {
                                text: qsTr("Show")
                                name: qsTr("Show the music on %1").arg(serverRow.name)
                                onClicked: {
                                    servers.show(serverRow.key)
                                    window.show("server")
                                }
                            }
                            TextButton {
                                text: qsTr("Forget")
                                name: qsTr("Forget %1").arg(serverRow.name)
                                onClicked: servers.forget(serverRow.key)
                            }
                            Field {
                                least: 200
                                hint: qsTr("Another name for it")
                                onAccepted: {
                                    if (text.trim().length > 0) servers.rename(serverRow.key, text)
                                    text = ""
                                }
                            }
                        }
                    }
                }
            }
            Flow {
                Layout.fillWidth: true
                spacing: 8
                Field {
                    id: serverAddress
                    least: 300
                    hint: qsTr("its address: http://192.168.1.10:4533")
                    onAccepted: serverUser.take()
                }
                Field {
                    id: serverUser
                    least: 160
                    hint: qsTr("your name there")
                    onAccepted: serverPassword.take()
                }
                Field {
                    id: serverPassword
                    least: 160
                    hint: qsTr("your password there")
                    secret: true
                    onAccepted: page.addServer()
                }
                TextButton {
                    text: qsTr("Add")
                    name: qsTr("Add the server")
                    enabledNow: !servers.busy && serverAddress.text.trim().length > 0
                    onClicked: page.addServer()
                }
            }
            Label2 {
                visible: servers.said.length > 0 && page.tab === "library"
                Layout.fillWidth: true
                Layout.maximumWidth: 760
                font.pixelSize: Theme.normal
                lineHeight: 1.2
                wrapMode: Text.Wrap
                text: servers.said
                color: servers.failed ? Theme.signal : Theme.dim
            }

            // What another player kept: ratings, how often each file was played, playlists.
            Label2 {
                Layout.topMargin: 28
                text: qsTr("Import: from another player")
                caps: true
                font.pixelSize: Theme.normal
                color: Theme.paper
            }
            Label2 {
                visible: page.explanations
                Layout.fillWidth: true
                Layout.maximumWidth: 760
                font.pixelSize: Theme.normal
                lineHeight: 1.2
                wrapMode: Text.Wrap
                text: qsTr("Ratings, play counts and playlists that another player kept: Strawberry, Clementine, Rhythmbox, Kodi, the stickers of MPD, or the library list iTunes and MusicBee write. Its record is only read. A track rated here keeps its rating; plays are added, and taking in the same record again adds only what was played there since.")
            }
            Flow {
                Layout.fillWidth: true
                spacing: 8
                Repeater {
                    model: page.otherPlayers
                    TextButton {
                        required property var modelData
                        text: modelData.name
                        enabledNow: !importBusy
                        onClicked: if (enabledNow) library.lookAtPlayer(modelData.file)
                    }
                }
                TextButton { text: qsTr("Choose its file"); enabledNow: !importBusy; onClicked: if (enabledNow) playerChooser.open() }
            }
            Label2 {
                readonly property string state: library.playerImport.state || ""
                visible: state.length > 0
                Layout.fillWidth: true
                Layout.maximumWidth: 760
                font.pixelSize: Theme.normal
                lineHeight: 1.2
                wrapMode: Text.Wrap
                color: state === "failed" ? Theme.signal : Theme.paper
                text: state === "reading" ? qsTr("Reading what it kept…")
                      : state === "taking" ? qsTr("Taking it in…")
                      : ((state === "plan" ? qsTr("What taking in the record of %1 would do:").arg(library.playerImport.player)
                          : state === "done" ? qsTr("Taken in from %1:").arg(library.playerImport.player) : "")
                         + (state === "failed" ? "" : "\n") + (library.playerImport.lines || []).join("\n"))
            }
            Flow {
                Layout.fillWidth: true
                spacing: 8
                visible: (library.playerImport.state || "") === "plan" || (library.playerImport.state || "") === "done"
                TextButton {
                    visible: library.playerImport.state === "plan" && library.playerImport.changes === true
                    text: qsTr("Take it in")
                    strong: true
                    onClicked: library.takeInPlayer()
                }
                TextButton {
                    text: library.playerImport.state === "done" ? qsTr("Done") : qsTr("Not now")
                    onClicked: library.forgetPlayerImport()
                }
            }

            // Ratings in the files themselves: read with them (a library from before has them only
            // for the files read since), and the library's own written into them on asking.
            Label2 {
                Layout.topMargin: 28
                text: qsTr("Ratings in the files")
                caps: true
                font.pixelSize: Theme.normal
                color: Theme.paper
            }
            Label2 {
                Layout.fillWidth: true
                Layout.maximumWidth: 760
                font.pixelSize: Theme.normal
                lineHeight: 1.2
                wrapMode: Text.Wrap
                text: qsTr("Ratings that other programs wrote into the files themselves are taken when the files are read. The library's ratings can be written into the files as well, where other players look for them; each file is written as a copy that is checked, tags and audio, before it takes the file's place.")
            }
            RowLayout {
                Layout.fillWidth: true
                spacing: 12
                visible: page.ratingsUnread > 0 && !library.scanning
                Label2 {
                    Layout.fillWidth: true
                    Layout.maximumWidth: 640
                    font.pixelSize: Theme.normal
                    lineHeight: 1.2
                    wrapMode: Text.Wrap
                    text: qsTr("%n file(s) have not been read since, and so not for their ratings.", "", page.ratingsUnread)
                }
                TextButton {
                    text: qsTr("Read them for ratings")
                    onClicked: {
                        library.readRatingsInFiles()
                        page.ratingsUnread = 0
                    }
                }
            }
            TextButton {
                visible: (library.ratingsWrite.state || "") === ""
                text: qsTr("Write the ratings into the files")
                enabledNow: !library.writingNames && !library.scanning
                onClicked: if (enabledNow) library.planRatings()
            }
            Label2 {
                readonly property string state: library.ratingsWrite.state || ""
                readonly property var kept: library.ratingsWrite.kept || []
                visible: state.length > 0
                Layout.fillWidth: true
                Layout.maximumWidth: 760
                font.pixelSize: Theme.normal
                lineHeight: 1.2
                wrapMode: Text.Wrap
                text: {
                    if (state === "looking") return qsTr("Looking at the files…")
                    if (state === "writing") return library.ratingsWrite.text || ""
                    const files = library.ratingsWrite.files || 0, already = library.ratingsWrite.already || 0
                    let lines = []
                    if (state === "plan") {
                        lines.push(files === 0 && kept.length === 0 ? qsTr("Every file says the rating the library has.")
                                   : qsTr("%n file(s) would get the library's rating.", "", files))
                    } else {
                        lines.push(qsTr("Written: %n file(s).", "", files))
                        if (library.ratingsWrite.cancelled) lines.push(qsTr("Stopped before it was done; the files that were not reached are as they were."))
                    }
                    if (already > 0 && (files > 0 || state === "done")) lines.push(qsTr("%n more say it already.", "", already))
                    if (kept.length > 0) {
                        lines.push(qsTr("%n file(s) keep it in the library only:", "", kept.length))
                        for (let i = 0; i < Math.min(kept.length, 5); ++i) lines.push("  " + kept[i].file + ": " + kept[i].why)
                        if (kept.length > 5) lines.push("  …")
                    }
                    return lines.join("\n")
                }
            }
            Flow {
                Layout.fillWidth: true
                spacing: 8
                visible: (library.ratingsWrite.state || "") !== "" && (library.ratingsWrite.state || "") !== "looking"
                TextButton {
                    visible: library.ratingsWrite.state === "plan" && (library.ratingsWrite.files || 0) > 0
                    text: qsTr("Write them")
                    strong: true
                    onClicked: library.writeRatings()
                }
                TextButton {
                    visible: library.ratingsWrite.state === "writing"
                    text: qsTr("Stop")
                    onClicked: library.stopWritingNames()
                }
                TextButton {
                    visible: library.ratingsWrite.state !== "writing"
                    text: library.ratingsWrite.state === "done" ? qsTr("Done") : qsTr("Not now")
                    onClicked: library.forgetRatingsWrite()
                }
            }
        }

        ColumnLayout {
            Layout.fillWidth: true
            spacing: 12
            Layout.minimumWidth: 0
            readonly property string searchPart: "output"
            visible: page.tab === searchPart
            Flow {
                Layout.fillWidth: true
                Layout.topMargin: 18
                spacing: 14
                Label2 { id: outputsHeading; text: qsTr("Where the sound goes"); caps: true; color: Theme.paper; font.pixelSize: Theme.normal }
                Label2 { visible: playback.listingOutputs; text: qsTr("asking the sound system") }
                Label2 {
                    visible: !playback.listingOutputs
                    text: qsTr("look again")
                    caps: true
                    font.pixelSize: Theme.normal
                    color: againArea.containsMouse ? Theme.signal : Theme.dim
                    Accessible.ignored: true
                    Press { id: againArea; anchors.margins: -6; ring: 4; name: qsTr("Look for outputs again"); onActivated: playback.listOutputs() }
                }
                // For a fault on the device: what Arietta, the sound system and the driver know of it.
                Label2 {
                    text: qsTr("report about the one in use")
                    caps: true
                    font.pixelSize: Theme.normal
                    color: reportArea.containsMouse ? Theme.signal : Theme.dim
                    Accessible.ignored: true
                    Press { id: reportArea; anchors.margins: -6; ring: 4; name: qsTr("Report about the output in use"); onActivated: ApplicationWindow.window.openReport() }
                }
            }
            GridLayout {
                id: outputParts
                // What is to be known of players on the network, and where one is added, stands beside the list
                // where there is room for both, and under it where there is not.
                readonly property bool beside: width >= 940
                Layout.fillWidth: true
                Layout.maximumWidth: 1560
                Layout.topMargin: 2
                columns: beside ? 2 : 1
                columnSpacing: 24
                rowSpacing: 14
                ColumnLayout {
                    Layout.fillWidth: true
                    Layout.alignment: Qt.AlignTop
                    spacing: 12
                    Rectangle {
                        id: outputFrame
                        objectName: "outputFrame"
                        Layout.fillWidth: true
                        visible: outputList.count > 0
                        implicitHeight: outputList.contentHeight + 2
                        color: "transparent"
                        border.color: Theme.line
                        ListView {
                            id: outputList
                            x: 1
                            y: 1
                            width: parent.width - 2
                            height: contentHeight
                            model: playback.outputs
                            interactive: false
                            delegate: Rectangle {
                                id: row
                                required property string kind
                                required property string outputId
                                required property string name
                                required property string detail
                                required property bool chosen
                                required property bool added
                                required property bool away
                                required property int index
                                width: outputList.width
                                height: Math.max(52, words.implicitHeight + 18)
                                color: outputArea.containsMouse ? Theme.raised : row.chosen ? Theme.panel : "transparent"
                                Rectangle { visible: row.index > 0; width: parent.width; height: 1; color: Theme.line }
                                Rectangle { visible: row.chosen; width: 4; height: parent.height; color: Theme.signal }
                                // The two bars of the mark, lit for the one in use.
                                Column {
                                    x: 16
                                    y: words.y + 5
                                    spacing: 3
                                    Repeater {
                                        model: 2
                                        Rectangle { width: 12; height: 3; color: row.chosen ? Theme.signal : Theme.line }
                                    }
                                }
                                Column {
                                    id: words
                                    x: 42
                                    width: parent.width - x - 14 - (ends.width > 0 ? ends.width + 12 : 0)
                                    anchors.verticalCenter: parent.verticalCenter
                                    spacing: 3
                                    Text {
                                        textFormat: Text.PlainText
                                        width: parent.width
                                        text: row.name
                                        color: row.chosen ? Theme.signal : Theme.paper
                                        font.pixelSize: Theme.normal
                                        elide: Text.ElideRight
                                    }
                                    Label2 { width: parent.width; text: row.detail + (row.away ? " · " + qsTr("no answer") : ""); wrapMode: Text.Wrap; elide: Text.ElideNone }
                                }
                                Press {
                                    id: outputArea
                                    role: Accessible.RadioButton
                                    checkable: true
                                    checked: row.chosen
                                    name: row.name
                                    description: row.detail
                                    onActivated: playback.chooseOutput(row.kind, row.outputId)
                                }
                                Row {
                                    id: ends
                                    anchors.right: parent.right
                                    anchors.rightMargin: 12
                                    anchors.verticalCenter: parent.verticalCenter
                                    spacing: 12
                                    InUse { visible: row.chosen; anchors.verticalCenter: parent.verticalCenter }
                                    // A player the listener named by its address is kept until they take it out.
                                    TextButton {
                                        visible: row.added
                                        text: qsTr("Take out")
                                        name: qsTr("Take out %1").arg(row.name)
                                        onClicked: playback.forgetPlayer(row.outputId)
                                    }
                                }
                            }
                        }
                    }
                    // ASIO® drivers (Windows): Steinberg's logo and words beside them, as its licence asks
                    // wherever ASIO is chosen or set up.
                    RowLayout {
                        visible: Qt.platform.os === "windows"
                        Layout.fillWidth: true
                        Layout.maximumWidth: 860
                        Layout.topMargin: 6
                        spacing: 16
                        AsioLogo {}
                        Label2 {
                            Layout.fillWidth: true
                            font.pixelSize: Theme.normal
                            lineHeight: 1.2
                            wrapMode: Text.Wrap
                            text: qsTr("An ASIO® driver in the list is the device maker's own way to the device alone, with nothing of Windows' in between. Arietta plays two channels through it, on its first two outputs, and native DSD where the driver takes it. ASIO is a registered trademark of Steinberg Media Technologies GmbH.")
                        }
                    }
                }
                ColumnLayout {
                    Layout.fillWidth: !outputParts.beside
                    Layout.preferredWidth: outputParts.beside ? Math.max(426, Math.min(560, outputParts.width * 0.38)) : -1
                    Layout.alignment: Qt.AlignTop
                    spacing: 14
                    Rectangle {
                        objectName: "playersFrame"
                        Layout.fillWidth: true
                        implicitHeight: players.implicitHeight + 30
                        color: "transparent"
                        border.color: Theme.line
                        ColumnLayout {
                            id: players
                            x: 16
                            y: 14
                            width: parent.width - 32
                            spacing: 12
                            // Players on the network (receivers, streamers, loudspeakers that play what they are told to fetch).
                            Label2 {
                                Layout.fillWidth: true
                                font.pixelSize: Theme.normal
                                lineHeight: 1.2
                                wrapMode: Text.Wrap
                                text: qsTr("A player on the network (a receiver, a streamer, a loudspeaker or television with Google Cast or AirPlay) is in the list when it answers. Chosen, it plays what Arietta plays: Arietta sends the sound from this computer, so this computer stays on. ")
                                      + qsTr("The player keeps its own volume: turn it down before the first try. A jump or another track is heard a few seconds late there. DSD goes out as DSD if the player says it takes DSD files (and then has no volume of Arietta's), else as PCM. What the player does with the sound cannot be checked, so the mark's bars stay unlit. ")
                                      + qsTr("Google Cast devices are sent up to 96 kHz and 24 bits, AirPlay receivers 44.1 kHz and 16 bits (more is resampled and dithered), and those by the first AirPlay's way, which most of them take: one that takes AirPlay 2 alone is not listed.")
                            }
                            Label2 {
                                Layout.topMargin: 2
                                Layout.fillWidth: true
                                text: qsTr("A player that is not in the list")
                                color: Theme.paper
                                font.pixelSize: Theme.normal
                                wrapMode: Text.Wrap
                                elide: Text.ElideNone
                            }
                            Flow {
                                Layout.fillWidth: true
                                spacing: 8
                                Field {
                                    id: playerAddress
                                    least: 290
                                    hint: qsTr("its address on the network, like 192.168.1.20")
                                    onAccepted: addPlayerButton.clicked()
                                }
                                TextButton {
                                    id: addPlayerButton
                                    text: qsTr("Add")
                                    enabledNow: playerAddress.text.trim().length > 0
                                    onClicked: {
                                        playback.addPlayer(playerAddress.text)
                                        playerAddress.text = ""
                                    }
                                }
                            }
                            // An endpoint of Arietta's own just added (or chosen) that has no key of this Arietta
                            // yet: its figures are asked for here, where its address was typed, and say whose.
                            ColumnLayout {
                                id: pairing
                                readonly property string endpoint: playback.toPair.name || ""
                                Layout.fillWidth: true
                                spacing: 6
                                visible: (playback.toPair.id || "") !== ""
                                onVisibleChanged: if (visible) pairFigures.forceActiveFocus()
                                Label2 {
                                    Layout.fillWidth: true
                                    font.pixelSize: Theme.normal
                                    lineHeight: 1.2
                                    wrapMode: Text.Wrap
                                    color: Theme.paper
                                    text: qsTr("%1 is an endpoint of Arietta's own that is not paired with this Arietta yet. Type the six figures it shows (in the window where it runs):").arg(pairing.endpoint)
                                }
                                RowLayout {
                                    Layout.fillWidth: true
                                    spacing: 8
                                    Field {
                                        id: pairFigures
                                        Layout.fillWidth: true
                                        hint: qsTr("the six figures %1 shows").arg(pairing.endpoint)
                                        onAccepted: pairButton.clicked()
                                    }
                                    TextButton {
                                        id: pairButton
                                        text: playback.pairing ? qsTr("Pairing…") : qsTr("Pair")
                                        strong: true
                                        enabledNow: !playback.pairing && /^[0-9]{6}$/.test(pairFigures.text.trim())
                                        onClicked: {
                                            playback.pairEndpoint(pairFigures.text)
                                            pairFigures.text = ""
                                        }
                                    }
                                }
                            }
                            Label2 {
                                visible: page.explanations
                                Layout.fillWidth: true
                                font.pixelSize: Theme.normal
                                lineHeight: 1.2
                                wrapMode: Text.Wrap
                                text: qsTr("If a player is not found by itself, or is told to play and stays silent, a firewall on this computer is the usual reason: it must let the local network in at port 19870 (with ufw: sudo ufw allow from 192.168.1.0/24 to any port 19870, with your own network's numbers).")
                            }
                            // An endpoint of Arietta's own (arietta-endpoint on a computer beside a DAC).
                            Label2 {
                                visible: page.explanations
                                Layout.fillWidth: true
                                font.pixelSize: Theme.normal
                                lineHeight: 1.2
                                wrapMode: Text.Wrap
                                text: qsTr("An endpoint of Arietta's own is a small program, arietta-endpoint, on a computer beside a DAC: it is added by its address, as a player is, and paired once with the six figures it shows. It plays what Arietta sends it through its own output, with that DAC's clock, and says what becomes of the sound there, so the mark's bars can light. Every piece is checked on arrival. Its computer must let the local network in at port 19871.")
                            }
                        }
                    }
                    Label2 {
                        Layout.fillWidth: true
                        Layout.maximumWidth: 760
                        Layout.topMargin: 4
                        font.pixelSize: Theme.normal
                        lineHeight: 1.2
                        wrapMode: Text.Wrap
                        color: Theme.paper
                        text: qsTr("The settings that follow belong to the output in use. Another output has its own: what suits headphones stays with the headphones.")
                    }
                    TextButton {
                        text: qsTr("Presets of these settings")
                        onClicked: page.reveal({ part: "sound", target: presetsHeading })
                    }
                }
            }
        }

        ColumnLayout {
            Layout.fillWidth: true
            spacing: 12
            Layout.minimumWidth: 0
            readonly property string searchPart: "output"
            visible: page.tab === searchPart
            // Upsampling, and the filter that does it (and every other change of rate Arietta makes).
            Label2 {
                Layout.topMargin: 28
                text: qsTr("Upsampling")
                caps: true
                font.pixelSize: Theme.normal
                color: Theme.paper
            }
            Flow {
                Layout.fillWidth: true
                spacing: 8
                // Quieter while "everything as DSD" is on, which raises the rate itself (and can still be set).
                opacity: playback.toDsd === 0 ? 1 : 0.45
                TextButton { choice: true; text: qsTr("Off"); lit: !playback.upsampling; onClicked: playback.setUpsampling(false) }
                TextButton { choice: true; text: qsTr("On"); lit: playback.upsampling; onClicked: playback.setUpsampling(true) }
            }
            // Which rate it goes to (UpsampleTo's words), while it is on.
            Flow {
                Layout.fillWidth: true
                visible: playback.upsampling
                spacing: 8
                opacity: playback.toDsd === 0 ? 1 : 0.45
                Repeater {
                    model: [{ word: qsTr("As high as it goes"), value: "highest" }, { word: qsTr("Twice the file's rate"), value: "2x" }, { word: qsTr("Four times"), value: "4x" },
                            { word: qsTr("Up to 192 kHz"), value: "192k" }, { word: qsTr("192 kHz for everything"), value: "192k,any" }]
                    TextButton {
                        choice: true
                        required property var modelData
                        text: modelData.word
                        lit: playback.upsampleTo === modelData.value
                        onClicked: playback.setUpsampleTo(modelData.value)
                    }
                }
            }
            Label2 {
                visible: page.explanations || playback.toDsd !== 0
                Layout.fillWidth: true
                Layout.maximumWidth: 760
                font.pixelSize: Theme.normal
                lineHeight: 1.2
                wrapMode: Text.Wrap
                text: playback.toDsd !== 0
                      ? qsTr("Not in use now: \"everything as DSD\" is on (below), and making DSD%1 raises the rate by itself, far beyond any PCM rate, through the filter chosen here. Upsampling is used only where PCM has to be played after all: while the volume is turned down, or to an output that takes no DSD.").arg(playback.toDsd)
                      : (!playback.upsampling ? qsTr("Off: PCM goes out at the file's own rate, untouched.")
                         : (playback.upsampleTo === "2x" ? qsTr("PCM goes out at twice the file's rate (44.1 kHz as 88.2, 48 as 96) where this output has it.")
                            : playback.upsampleTo === "4x" ? qsTr("PCM goes out at four times the file's rate (44.1 kHz as 176.4, 48 as 192) or twice, as far as this output goes.")
                            : playback.upsampleTo === "192k" ? qsTr("PCM goes out at the highest rate up to 192 kHz this output has that is 2, 4 or 8 times the file's own (44.1 kHz as 176.4).")
                            : playback.upsampleTo === "192k,any" ? qsTr("PCM goes out at 192 kHz whatever the file's rate (44.1 kHz too, by a ratio that is no whole number), or at the highest rate below it this output has.")
                            : qsTr("PCM goes out at the highest rate this output has that is 2, 4, 8 or 16 times the file's own."))
                           + qsTr(" So the work a DAC otherwise does in its chip is done here, with a longer filter. DSD is left alone."))
            }
            Label2 {
                Layout.topMargin: 6
                text: qsTr("The filter for it")
            }
            Flow {
                Layout.fillWidth: true
                spacing: 8
                Repeater {
                    model: [{ word: qsTr("Sharp"), filter: 0 }, { word: qsTr("Sharp, ringing behind"), filter: 1 }, { word: qsTr("Gentle"), filter: 2 }, { word: qsTr("Gentle, ringing behind"), filter: 3 },
                            { word: qsTr("Sharp, little ringing before"), filter: 4 }, { word: qsTr("Apodizing"), filter: 5 }]
                    TextButton {
                        choice: true
                        required property var modelData
                        text: modelData.word
                        lit: playback.filter === modelData.filter
                        onClicked: playback.setFilter(modelData.filter)
                    }
                }
            }
            Label2 {
                visible: page.explanations
                Layout.fillWidth: true
                Layout.maximumWidth: 760
                font.pixelSize: Theme.normal
                lineHeight: 1.2
                wrapMode: Text.Wrap
                text: (playback.filter === 0 ? qsTr("Sharp: keeps everything up to 20 kHz (for 44.1 kHz audio) and nothing above 22. It rings for a few milliseconds at that edge, half before a sound and half behind it.")
                       : playback.filter === 1 ? qsTr("Sharp, ringing behind: the same in level, with all of its ringing behind a sound and none before it. The top of the band comes a little later than the rest.")
                       : playback.filter === 2 ? qsTr("Gentle: lets go from 16 kHz on (0.6 dB down at 20 kHz, for 44.1 kHz audio) and is a sixth as long, so it rings that much less. A faint copy of the music's top is left just above 22 kHz.")
                       : playback.filter === 3 ? qsTr("Gentle, ringing behind: the gentle one with all of its ringing behind a sound.")
                       : playback.filter === 4 ? qsTr("Sharp, little ringing before: the sharp one in level, its ringing moved so that only a little of it comes before a sound (some 30 dB less than the sharp one's a millisecond before) and the rest behind, with less of it after than the one that rings only behind.")
                       : qsTr("Apodizing: keeps everything up to 19 kHz and nothing above 20.1 (for 44.1 kHz audio), with all of its ringing behind a sound. Because it ends below the recording's own filter, it also takes away the ringing that filter left before the sounds. The first time it is needed for a rate it takes a second or two to design."))
                      + qsTr(" It is used wherever Arietta changes the sample rate: here, when an output cannot run at a file's rate, and as the first step of \"everything as DSD\".")
            }

            // Everything as DSD: PCM is made into DSD on its way out, for a DAC one prefers to feed DSD.
            Label2 {
                Layout.topMargin: 28
                text: qsTr("PCM to DSD: everything as DSD")
                caps: true
                font.pixelSize: Theme.normal
                color: Theme.paper
            }
            Flow {
                Layout.fillWidth: true
                spacing: 8
                Repeater {
                    model: [{ word: qsTr("Off"), multiple: 0 }, { word: "DSD64", multiple: 64 }, { word: "DSD128", multiple: 128 }, { word: "DSD256", multiple: 256 }, { word: "DSD512", multiple: 512 }]
                    TextButton {
                        choice: true
                        required property var modelData
                        text: modelData.word
                        lit: playback.toDsd === modelData.multiple
                        onClicked: playback.setToDsd(modelData.multiple)
                    }
                }
            }
            Label2 {
                visible: page.explanations
                Layout.fillWidth: true
                Layout.maximumWidth: 760
                font.pixelSize: Theme.normal
                lineHeight: 1.2
                wrapMode: Text.Wrap
                text: (playback.toDsd === 0 ? qsTr("Off: PCM goes out as PCM.")
                       : playback.dsdStays
                       ? qsTr("PCM is made into DSD%1 on its way out, with Arietta's own modulator, as loud as it would be from a disc. DSD that nothing is done to still goes out as it is; DSD that the equaliser or crossfeed turned into PCM leaves as DSD again. Where the output takes no such DSD, PCM is played.").arg(playback.toDsd)
                       : qsTr("PCM is made into DSD%1 on its way out, with Arietta's own modulator, as loud as it would be from a disc. DSD that nothing is done to still goes out as it is; DSD that the equaliser or crossfeed turned into PCM leaves as DSD again. Where the output takes no such DSD, and while the volume is turned down, PCM is played.").arg(playback.toDsd))
                      + qsTr(" For a DAC you prefer to feed DSD. It takes processor time, more so at the higher rates.")
            }
            // DSD that has to be changed on the way: as PCM, or made anew as DSD.
            Label2 {
                Layout.topMargin: 28
                text: qsTr("DSD that is changed")
                caps: true
                font.pixelSize: Theme.normal
                color: Theme.paper
            }
            Flow {
                Layout.fillWidth: true
                spacing: 8
                TextButton { choice: true; text: qsTr("Goes out as PCM"); lit: !playback.dsdStays; onClicked: playback.setDsdStays(false) }
                TextButton { choice: true; text: qsTr("Made anew as DSD"); lit: playback.dsdStays; onClicked: playback.setDsdStays(true) }
            }
            Label2 {
                visible: page.explanations || playback.dsdStays
                Layout.fillWidth: true
                Layout.maximumWidth: 760
                font.pixelSize: Theme.normal
                lineHeight: 1.2
                wrapMode: Text.Wrap
                text: (playback.dsdStays
                       ? qsTr("Where DSD has to be changed (the volume turned down, the equaliser, crossfeed, the correction filter, levelling, a mix), it is made into PCM for that and then into DSD again at its own rate by Arietta's modulator, so the DAC stays in DSD. It is no longer the file's own DSD, and the way to the device says so. The volume then works before the modulator: a change is heard as late as what is queued, about two seconds.")
                       : qsTr("Where DSD has to be changed (the volume turned down, the equaliser, crossfeed, the correction filter, levelling, a mix), it is made into PCM and goes out as PCM."))
                      + qsTr(" DSD that nothing is done to always goes out as it is.")
            }
            // Which modulator makes the DSD, while it is on.
            Label2 {
                Layout.topMargin: 6
                visible: playback.toDsd !== 0 || playback.dsdStays
                text: qsTr("The modulator")
            }
            Flow {
                Layout.fillWidth: true
                visible: playback.toDsd !== 0 || playback.dsdStays
                spacing: 8
                Repeater {
                    model: [{ word: qsTr("Looks ahead"), order: 0 }, { word: qsTr("Order 7"), order: 7 }, { word: qsTr("Order 5"), order: 5 }]
                    TextButton {
                        choice: true
                        required property var modelData
                        text: modelData.word
                        lit: playback.modulator === modelData.order
                        onClicked: playback.setModulator(modelData.order)
                    }
                }
            }
            Label2 {
                Layout.fillWidth: true
                Layout.maximumWidth: 760
                visible: page.explanations && (playback.toDsd !== 0 || playback.dsdStays)
                font.pixelSize: Theme.normal
                lineHeight: 1.2
                wrapMode: Text.Wrap
                text: playback.modulator === 7 ? qsTr("Order 7: the plain modulator, light on the processor, with some 25 dB more noise below 20 kHz at DSD64 than the one that looks ahead.")
                      : playback.modulator === 5 ? qsTr("Order 5: the plain modulator of a lower order, with some 17 dB more noise below 20 kHz than order 7.")
                      : qsTr("Looks ahead: each bit is decided 64 samples later, from eight ways of going on, so that a stronger modulator can run without overload: its noise below 20 kHz is some 25 dB lower at DSD64 than the plain one's. It needs a fast processor, so it is used at DSD64 and DSD128 where this computer keeps up with it, and the plain one of order 7 elsewhere; the way to the device says which.")
            }
            // What it means for the track that plays: a file that is DSD already is left alone.
            Label2 {
                Layout.fillWidth: true
                Layout.maximumWidth: 760
                visible: text.length > 0
                font.pixelSize: Theme.normal
                lineHeight: 1.2
                wrapMode: Text.Wrap
                text: playback.toDsdNow
                color: Theme.paper
            }

            // An AirPlay receiver plays what it is sent so long after: how long a jump or a resume
            // takes to be heard. Kept with the output.
            Label2 {
                Layout.topMargin: 28
                readonly property bool offered: playback.outputKind === "airplay"
                visible: offered
                text: qsTr("AirPlay: delay on the receiver")
                caps: true
                font.pixelSize: Theme.normal
                color: Theme.paper
            }
            Flow {
                Layout.fillWidth: true
                visible: playback.outputKind === "airplay"
                spacing: 8
                Repeater {
                    model: [0.25, 0.5, 1, 2]
                    TextButton {
                        choice: true
                        required property var modelData
                        text: qsTr("%1 s").arg(modelData.toLocaleString(Qt.locale(), "f", modelData === 0.25 ? 2 : modelData < 1 ? 1 : 0))
                        lit: Math.abs(playback.airplayDelay - modelData) < 0.001
                        onClicked: playback.setAirplayDelay(modelData)
                    }
                }
            }
            Label2 {
                Layout.fillWidth: true
                Layout.maximumWidth: 760
                visible: playback.outputKind === "airplay"
                font.pixelSize: Theme.normal
                lineHeight: 1.2
                wrapMode: Text.Wrap
                text: qsTr("The receiver plays the music this long after it is sent, so a jump, a resume or the first track take this long to be heard. Shorter needs a network that delays and loses less: if the sound drops out, choose more. Where the receiver says it needs more, it gets more.")
            }

            // What a player on the network can play it does not always say. Kept with the output.
            Label2 {
                Layout.topMargin: 28
                readonly property bool offered: page.toNetworkPlayer
                visible: offered
                text: qsTr("Network player: sent at most")
                caps: true
                font.pixelSize: Theme.normal
                color: Theme.paper
            }
            Flow {
                Layout.fillWidth: true
                visible: page.toNetworkPlayer
                spacing: 8
                Repeater {
                    model: [{ khz: 0, word: qsTr("As the music has it") }, { khz: 96, word: qsTr("96 kHz, 24 bits") }, { khz: 48, word: qsTr("48 kHz, 16 bits") }]
                    TextButton {
                        choice: true
                        required property var modelData
                        text: modelData.word
                        lit: playback.sentAtMost === modelData.khz
                        onClicked: playback.setSentAtMost(modelData.khz)
                    }
                }
            }
            Label2 {
                Layout.fillWidth: true
                Layout.maximumWidth: 760
                visible: page.toNetworkPlayer
                font.pixelSize: Theme.normal
                lineHeight: 1.2
                wrapMode: Text.Wrap
                text: playback.sentLess !== "" ? playback.sentLess
                      : playback.sentAtMost === 0 ? qsTr("Choose less if the player shows an error or stays silent: not every one says what it cannot play. PCM goes out as the file has it, as far as the player is known to take it, and DSD as DSD where the player says it takes that, else as PCM at 88.2 or 96 kHz.")
                      : qsTr("What is above this is resampled by Arietta, and DSD goes out as PCM. Choose more if the player plays everything it is sent.")
            }
            // How it is given the tracks: which player goes from one to the next without a gap only trying shows.
            Label2 {
                Layout.topMargin: 28
                readonly property bool offered: page.toNetworkPlayer
                visible: offered
                text: qsTr("Network player: tracks")
                caps: true
                font.pixelSize: Theme.normal
                color: Theme.paper
            }
            Flow {
                Layout.fillWidth: true
                visible: page.toNetworkPlayer
                spacing: 8
                Repeater {
                    model: [{ how: "each", word: qsTr("Each by itself") }, { how: "joined", word: qsTr("Joined where the music runs on") }, { how: "one", word: qsTr("All in one stream") }]
                    TextButton {
                        choice: true
                        required property var modelData
                        text: modelData.word
                        lit: playback.tracksSent === modelData.how
                        onClicked: playback.setTracksSent(modelData.how)
                    }
                }
            }
            Label2 {
                Layout.fillWidth: true
                Layout.maximumWidth: 760
                visible: page.toNetworkPlayer
                font.pixelSize: Theme.normal
                lineHeight: 1.2
                wrapMode: Text.Wrap
                text: playback.tracksSent === "one" ? qsTr("The player gets one stream without an end: never a gap, but it shows neither the title nor the time of what plays.")
                      : playback.tracksSent !== "joined" ? qsTr("The player shows each track with its title, cover and time. Between tracks that run on into each other there is a short gap where the player does not fetch the next one ahead.")
                      : qsTr("Tracks that run on into each other are sent as one piece, without a gap: the player shows their titles together and the time of all of them. Once it has shown that it goes from one track to the next without a gap, each goes by itself.")
            }

            // DSD over PCM: a word about the output's DAC, so kept with the output.
            Label2 {
                Layout.topMargin: 28
                text: qsTr("DoP: DSD over PCM")
                caps: true
                font.pixelSize: Theme.normal
                color: Theme.paper
            }
            Flow {
                Layout.fillWidth: true
                spacing: 8
                TextButton { choice: true; text: qsTr("Off"); lit: !playback.dop; onClicked: playback.setDop(false) }
                TextButton { choice: true; text: qsTr("On"); lit: playback.dop; onClicked: playback.setDop(true) }
            }
            Label2 {
                Layout.fillWidth: true
                Layout.maximumWidth: 760
                font.pixelSize: Theme.normal
                lineHeight: 1.2
                wrapMode: Text.Wrap
                text: (playback.dop ? (playback.dopFor === "" ? qsTr("On: where the output does not take DSD as DSD, it is sent inside PCM (DoP), and the DAC takes it out again.")
                                                              : qsTr("On for %1 alone: where it does not take DSD as DSD, it is sent inside PCM (DoP), and the DAC takes it out again. Another device that the music goes to later gets PCM, unless you press “On” again while it plays there.").arg(playback.dopFor))
                                    : qsTr("Off: where the output does not take DSD as DSD, it is converted to PCM."))
                      + qsTr(" Only for a device whose maker says it takes DoP: one that does not plays it as faint noise or not at all. Most receivers take DSD over HDMI only from disc players, in a form a computer's HDMI output cannot send, and DoP not at all; if yours says it does, switch it on for that output.")
            }

            // The volume of DSD by the DAC's own control: only on the direct way, where it is
            // certain which control is the device's. Kept with the output.
            Label2 {
                Layout.topMargin: 28
                readonly property bool offered: playback.outputKind === "alsa" && Qt.platform.os === "linux"
                visible: offered
                text: qsTr("DSD volume: the DAC's own control")
                caps: true
                font.pixelSize: Theme.normal
                color: Theme.paper
            }
            Flow {
                Layout.fillWidth: true
                visible: playback.outputKind === "alsa" && Qt.platform.os === "linux"
                spacing: 8
                TextButton { choice: true; text: qsTr("Off"); lit: !playback.cardVolume; onClicked: playback.setCardVolume(false) }
                TextButton { choice: true; text: qsTr("On"); lit: playback.cardVolume; onClicked: playback.setCardVolume(true) }
            }
            Label2 {
                Layout.fillWidth: true
                Layout.maximumWidth: 760
                visible: playback.outputKind === "alsa" && Qt.platform.os === "linux"
                font.pixelSize: Theme.normal
                lineHeight: 1.2
                wrapMode: Text.Wrap
                text: (playback.cardVolume
                       ? qsTr("On: while DSD plays as DSD, Arietta's volume turns the DAC's own volume control down from where it stands, and puts it back when the music stops. The DSD stays the file's own, every bit. Only where the device has one volume control of its own; elsewhere this does nothing.")
                       : qsTr("Off: DSD cannot be turned down as DSD, so it is converted to PCM while the volume is down (or made anew as DSD, as chosen above)."))
                      + qsTr(" Some DACs apply their own volume to PCM only: try it with the volume low first, and listen whether turning it down makes DSD quieter.")
            }

            // DSD made into PCM: where the output takes no DSD, or something works on PCM.
            Label2 {
                Layout.topMargin: 28
                text: qsTr("DSD to PCM")
                caps: true
                font.pixelSize: Theme.normal
                color: Theme.paper
            }
            Flow {
                Layout.fillWidth: true
                spacing: 8
                Repeater {
                    model: [{ word: qsTr("Standard"), filter: 0 }, { word: qsTr("Steep"), filter: 1 }, { word: qsTr("Wide"), filter: 2 }]
                    TextButton {
                        choice: true
                        required property var modelData
                        text: modelData.word
                        lit: playback.dsdFilter === modelData.filter
                        onClicked: playback.setDsdToPcm(modelData.filter, playback.dsdUp)
                    }
                }
            }
            Label2 {
                visible: page.explanations
                Layout.fillWidth: true
                Layout.maximumWidth: 760
                font.pixelSize: Theme.normal
                lineHeight: 1.2
                wrapMode: Text.Wrap
                text: (playback.dsdFilter === 1 ? qsTr("Steep: flat to 20 kHz, nothing above 24 kHz. Next to none of DSD's own noise, which rises above 20 kHz, reaches the PCM; the filter rings a little longer, and takes more processor time.")
                       : playback.dsdFilter === 2 ? qsTr("Wide: flat to 40 kHz, nothing above 80 kHz. More of what a recording holds above 22 kHz, and more of DSD's own noise with it: on DSD64 much of what is above 30 kHz is that noise.")
                       : qsTr("Standard: flat to 22 kHz, nothing above 60 kHz. Short and gentle; some of DSD's noise above 22 kHz comes through, far above hearing."))
                      + qsTr(" Used wherever DSD becomes PCM: an output that takes no DSD, the volume turned down, the equaliser and the like. DSD that goes out as DSD is not touched.")
            }
            Label2 { text: qsTr("Its level") }
            Flow {
                Layout.fillWidth: true
                spacing: 8
                TextButton { choice: true; text: qsTr("As on the disc"); lit: !playback.dsdUp; onClicked: playback.setDsdToPcm(playback.dsdFilter, false) }
                TextButton { choice: true; text: qsTr("6 dB up"); lit: playback.dsdUp; onClicked: playback.setDsdToPcm(playback.dsdFilter, true) }
            }
            Label2 {
                Layout.fillWidth: true
                Layout.maximumWidth: 760
                font.pixelSize: Theme.normal
                lineHeight: 1.2
                wrapMode: Text.Wrap
                text: playback.dsdUp
                      ? qsTr("6 dB up: a disc's reference level becomes PCM's full scale, as loud as PCM masters usually are. Many discs go above that level, and what does is cut off at the device: Arietta counts such samples and says so. A track made equally loud is at the level that makes it so instead.")
                      : qsTr("As on the disc: a disc's reference level is 6 dB below PCM's full scale, so nothing can be cut off, and DSD sounds quieter than most PCM.")
            }

            // Dolby and DTS streams to a receiver that decodes them itself.
            Label2 {
                Layout.topMargin: 28
                text: qsTr("Passthrough: Atmos, DTS:X and other streams to a receiver")
                caps: true
                font.pixelSize: Theme.normal
                color: Theme.paper
            }
            Flow {
                Layout.fillWidth: true
                spacing: 8
                TextButton { choice: true; text: qsTr("Decoded here"); lit: !playback.streams; onClicked: playback.setStreams(false) }
                TextButton { choice: true; text: qsTr("As the file has it"); lit: playback.streams; onClicked: playback.setStreams(true) }
            }
            Label2 {
                visible: page.explanations
                Layout.fillWidth: true
                Layout.maximumWidth: 760
                font.pixelSize: Theme.normal
                lineHeight: 1.2
                wrapMode: Text.Wrap
                text: (playback.streams ? qsTr("Dolby Atmos (in Dolby Digital Plus or Dolby TrueHD), DTS:X, and Dolby Digital, Dolby Digital Plus, Dolby TrueHD, DTS and DTS-HD without them, go to the receiver as the file has them, and it decodes them itself. Atmos and DTS:X are heard only this way: decoded here, a file gives its channels and nothing more. Only where the output says its receiver takes them: an HDMI output chosen directly. While the volume here is turned down, or the equaliser or another setting above works on the sound, they are decoded here.")
                                        : qsTr("They are decoded here, to their channels, and go out as PCM like any file: without the heights and objects of Atmos and DTS:X, which only a receiver's own decoder makes of them."))
            }
            Label2 {
                Layout.fillWidth: true
                Layout.maximumWidth: 760
                visible: text.length > 0
                font.pixelSize: Theme.normal
                lineHeight: 1.2
                wrapMode: Text.Wrap
                text: playback.streamsNow
                color: Theme.paper
            }
        }

        ColumnLayout {
            Layout.fillWidth: true
            spacing: 12
            Layout.minimumWidth: 0
            readonly property string searchPart: "sound"
            visible: page.tab === searchPart
            // Everything equally loud: off unless asked for, and said in the path line when it does something.
            Label2 {
                Layout.topMargin: 28
                text: qsTr("ReplayGain: everything equally loud")
                caps: true
                font.pixelSize: Theme.normal
                color: Theme.paper
            }
            Flow {
                Layout.fillWidth: true
                spacing: 8
                Repeater {
                    model: [{ word: qsTr("Off"), mode: 0 }, { word: qsTr("By tracks"), mode: 1 }, { word: qsTr("By albums"), mode: 2 }, { word: qsTr("Automatic"), mode: 3 }]
                    TextButton {
                        choice: true
                        required property var modelData
                        text: modelData.word
                        lit: playback.levelMode === modelData.mode
                        onClicked: playback.setLevelMode(modelData.mode)
                    }
                }
                Item { width: 12; height: 1 }
                TextButton {
                    text: library.measuring ? qsTr("Stop measuring") : library.measurementStopped ? qsTr("Resume measuring") : qsTr("Measure now")
                    enabledNow: !library.empty
                    onClicked: library.measuring ? library.stopMeasuring() : library.measureLoudness()
                }
            }
            // The way says what is measured and matched; "How loud" below says to what level.
            Label2 {
                visible: page.explanations
                Layout.fillWidth: true
                Layout.maximumWidth: 760
                wrapMode: Text.Wrap
                font.pixelSize: Theme.normal
                lineHeight: 1.2
                text: playback.levelMode === 0 ? qsTr("Off: every track plays at its own level, untouched.")
                      : (playback.levelMode === 1 ? qsTr("By tracks: every track is brought to the loudness chosen under “How loud”, each measured by itself.")
                         : playback.levelMode === 2 ? qsTr("By albums: every album is brought to the loudness chosen under “How loud”, measured as a whole, so that its tracks stay as they are against each other: a quiet song stays quieter than a loud one.")
                         : qsTr("Automatic: by albums where the track before or after in the queue is of the same album (an album that plays in order), by tracks otherwise (tracks shuffled, a playlist of many albums)."))
                        + " " + qsTr("Never turned up so far that it clips. DSD that goes out as DSD keeps its level. New music is measured by itself.")
            }
            // What it does to what plays now, where that is not plain (Playback::soundNow).
            Label2 {
                Layout.fillWidth: true
                Layout.maximumWidth: 760
                visible: text.length > 0
                wrapMode: Text.Wrap
                font.pixelSize: Theme.normal
                lineHeight: 1.2
                text: playback.soundNow.level || ""
                color: Theme.paper
            }
            Label2 {
                Layout.fillWidth: true
                Layout.maximumWidth: 760
                wrapMode: Text.Wrap
                font.pixelSize: Theme.normal
                lineHeight: 1.2
                visible: text.length > 0
                text: library.loudnessText
                color: library.measuring ? Theme.signal : Theme.dim
            }
            SettingRow {
                visible: playback.levelMode !== 0
                title: qsTr("How loud")
                titleWidth: 0
                Repeater {
                    model: [{ word: "-23 LUFS", lufs: -23 }, { word: "-18 LUFS", lufs: -18 }, { word: "-14 LUFS", lufs: -14 }]
                    TextButton {
                        choice: true
                        required property var modelData
                        text: modelData.word
                        lit: playback.levelTarget === modelData.lufs
                        onClicked: playback.setLevelTarget(modelData.lufs)
                    }
                }
            }
            Label2 {
                visible: page.explanations && (playback.levelMode !== 0)
                Layout.fillWidth: true
                Layout.maximumWidth: 760
                wrapMode: Text.Wrap
                font.pixelSize: Theme.normal
                lineHeight: 1.2
                text: playback.levelTarget === -23 ? qsTr("-23 LUFS, as broadcasters do (EBU R 128): the quietest. There is room to bring almost every track up to it without going over full scale, so nearly everything ends up equally loud; turn your amplifier up to make up for it.")
                      : playback.levelTarget === -14 ? qsTr("-14 LUFS, as streaming services do: the loudest. A quiet track can only be brought up as far as its loudest moment allows, so quiet classical and jazz recordings often stay below the rest.")
                      : qsTr("-18 LUFS, ReplayGain's level: the usual middle way. Most tracks reach it; a few very quiet ones with loud moments stay a little below.")
            }
            // What was measured, written into the files for other players: only when asked, a plan first.
            TextButton {
                Layout.topMargin: 6
                visible: (library.loudnessWrite.state || "") === ""
                text: qsTr("Write the loudness into the files")
                enabledNow: !library.writingNames && !library.scanning && !library.measuring
                onClicked: if (enabledNow) library.planLoudness()
            }
            Label2 {
                visible: page.explanations && ((library.loudnessWrite.state || "") === "")
                Layout.fillWidth: true
                Layout.maximumWidth: 760
                wrapMode: Text.Wrap
                font.pixelSize: Theme.normal
                lineHeight: 1.2
                color: Theme.dim
                text: qsTr("For other players, so that they can play the music equally loud too: ReplayGain's tags (in Opus files their own), against -18 LUFS whatever is chosen above. Only what Arietta has measured; DSD files are left alone, since other players make PCM of them at levels of their own. Each file is written as a copy, checked to the last sample, and put in its place.")
            }
            Label2 {
                readonly property string state: library.loudnessWrite.state || ""
                readonly property var kept: library.loudnessWrite.kept || []
                visible: state.length > 0
                Layout.fillWidth: true
                Layout.maximumWidth: 760
                font.pixelSize: Theme.normal
                lineHeight: 1.2
                wrapMode: Text.Wrap
                text: {
                    if (state === "looking") return qsTr("Looking at the files…")
                    if (state === "writing") return library.loudnessWrite.text || ""
                    const files = library.loudnessWrite.files || 0, already = library.loudnessWrite.already || 0
                    let lines = []
                    if (state === "plan") {
                        lines.push(files === 0 && kept.length === 0 ? qsTr("Every file that was measured says so already (“Measure now” measures what is not).")
                                   : qsTr("%n file(s) would get the loudness that was measured.", "", files))
                    } else {
                        lines.push(qsTr("Written: %n file(s).", "", files))
                        if (library.loudnessWrite.cancelled) lines.push(qsTr("Stopped before it was done; the files that were not reached are as they were."))
                    }
                    if (already > 0 && (files > 0 || state === "done")) lines.push(qsTr("%n more say it already.", "", already))
                    if (kept.length > 0) {
                        lines.push(qsTr("%n file(s) cannot take it:", "", kept.length))
                        for (let i = 0; i < Math.min(kept.length, 5); ++i) lines.push("  " + kept[i].file + ": " + kept[i].why)
                        if (kept.length > 5) lines.push("  …")
                    }
                    return lines.join("\n")
                }
            }
            Flow {
                Layout.fillWidth: true
                spacing: 8
                visible: (library.loudnessWrite.state || "") !== "" && (library.loudnessWrite.state || "") !== "looking"
                TextButton {
                    visible: library.loudnessWrite.state === "plan" && (library.loudnessWrite.files || 0) > 0
                    text: qsTr("Write them")
                    strong: true
                    onClicked: library.writeLoudness()
                }
                TextButton {
                    visible: library.loudnessWrite.state === "writing"
                    text: qsTr("Stop")
                    onClicked: library.stopWritingNames()
                }
                TextButton {
                    visible: library.loudnessWrite.state !== "writing"
                    text: library.loudnessWrite.state === "done" ? qsTr("Done") : qsTr("Not now")
                    onClicked: library.forgetLoudnessWrite()
                }
            }

            // Pre-emphasis: a treble boost some old CDs were mastered with, for the player to undo.
            Label2 {
                Layout.topMargin: 28
                text: qsTr("De-emphasis: pre-emphasis undone")
                caps: true
                font.pixelSize: Theme.normal
                color: Theme.paper
            }
            Flow {
                Layout.fillWidth: true
                spacing: 8
                TextButton {
                    choice: true
                    text: qsTr("Undone where the disc says so")
                    lit: playback.deemphasis
                    onClicked: playback.setDeemphasis(true)
                }
                TextButton {
                    choice: true
                    text: qsTr("Left as it is")
                    lit: !playback.deemphasis
                    onClicked: playback.setDeemphasis(false)
                }
            }
            Label2 {
                visible: page.explanations
                Layout.fillWidth: true
                Layout.maximumWidth: 760
                wrapMode: Text.Wrap
                font.pixelSize: Theme.normal
                lineHeight: 1.2
                text: qsTr("Some CDs, mostly from the 1980s, were mastered with their treble raised, for the player to lower again as the CD standard says. A disc says so of such a track, and so does the cue sheet of its rip (\u201cFLAGS PRE\u201d). Undone, they sound as they were meant to; left as they are, they have up to 10 dB too much treble. Other music is never touched.")
            }

            // The end of a track laid over the beginning of the next (crossfade.h); off unless asked for.
            Label2 {
                Layout.topMargin: 28
                text: qsTr("Crossfade")
                caps: true
                font.pixelSize: Theme.normal
                color: Theme.paper
            }
            Flow {
                Layout.fillWidth: true
                spacing: 8
                Repeater {
                    model: [{ word: qsTr("Off"), seconds: 0 }, { word: qsTr("2 s"), seconds: 2 }, { word: qsTr("4 s"), seconds: 4 },
                            { word: qsTr("6 s"), seconds: 6 }, { word: qsTr("10 s"), seconds: 10 }]
                    TextButton {
                        choice: true
                        required property var modelData
                        text: modelData.word
                        name: modelData.seconds > 0 ? qsTr("Crossfade of %1 seconds").arg(modelData.seconds) : qsTr("No crossfade")
                        lit: Math.abs(playback.crossfade - modelData.seconds) < 0.05
                        onClicked: playback.setCrossfade(modelData.seconds, playback.crossfadeWithinAlbums)
                    }
                }
            }
            Flow {
                Layout.fillWidth: true
                spacing: 8
                visible: playback.crossfade > 0
                TextButton {
                    choice: true
                    text: qsTr("Not within an album")
                    lit: !playback.crossfadeWithinAlbums
                    onClicked: playback.setCrossfade(playback.crossfade, false)
                }
                TextButton {
                    choice: true
                    text: qsTr("Also within an album")
                    lit: playback.crossfadeWithinAlbums
                    onClicked: playback.setCrossfade(playback.crossfade, true)
                }
            }
            Label2 {
                visible: page.explanations
                Layout.fillWidth: true
                Layout.maximumWidth: 760
                wrapMode: Text.Wrap
                font.pixelSize: Theme.normal
                lineHeight: 1.2
                text: qsTr("The end of a track fades out as the next one fades in over it, where the next one comes by itself (not after a click or a jump) and is played in the same way. Not for a disc in the drive, radio or talk, nor for DSD that goes out as DSD or a stream for a receiver. Between the tracks of one album it is left out unless asked for: many albums run from one track into the next. While a fade is heard, the path says so and the music is not bit-perfect; everywhere else it is as it was.")
            }
            // What it does to what plays now, where that is not plain (Playback::soundNow).
            Label2 {
                Layout.fillWidth: true
                Layout.maximumWidth: 760
                visible: text.length > 0
                wrapMode: Text.Wrap
                font.pixelSize: Theme.normal
                lineHeight: 1.2
                text: playback.soundNow.crossfade || ""
                color: Theme.paper
            }

            // Where bits are taken away (the volume turned down, a device of fewer bits), the
            // dither's hiss is shaped (dither.h).
            Label2 {
                Layout.topMargin: 28
                text: qsTr("Noise shaping")
                caps: true
                font.pixelSize: Theme.normal
                color: Theme.paper
            }
            Flow {
                Layout.fillWidth: true
                spacing: 8
                TextButton {
                    choice: true
                    text: qsTr("Hiss where the ear hears least")
                    lit: page.noiseShaping
                    onClicked: page.setNoiseShaping(true)
                }
                TextButton {
                    choice: true
                    text: qsTr("Even hiss")
                    lit: !page.noiseShaping
                    onClicked: page.setNoiseShaping(false)
                }
            }
            Label2 {
                visible: page.explanations
                Layout.fillWidth: true
                Layout.maximumWidth: 760
                wrapMode: Text.Wrap
                font.pixelSize: Theme.normal
                lineHeight: 1.2
                text: qsTr("Where Arietta takes bits away (the volume turned down, a device that takes 16 bits), it adds a faint hiss so that nothing quieter than the last bit is lost. At 16 bits and fewer, at 44.1 and 48 kHz, that hiss can be moved from the middle of the range, where the ear hears best, to the very top, where it hears least: up to 24 dB less where it matters, more above 15 kHz. Music played as it is, at full volume, is never touched.")
            }
            // What it does to what plays now, where that is not plain (Playback::soundNow).
            Label2 {
                Layout.fillWidth: true
                Layout.maximumWidth: 760
                visible: text.length > 0
                wrapMode: Text.Wrap
                font.pixelSize: Theme.normal
                lineHeight: 1.2
                text: playback.soundNow.noiseShaping || ""
                color: Theme.paper
            }

            // Another speed with the pitch kept (an audiobook faster), another pitch at the same
            // speed (a piece in another key to play along with).
            Label2 {
                Layout.topMargin: 28
                text: qsTr("Speed and pitch")
                caps: true
                font.pixelSize: Theme.normal
                color: Theme.paper
            }
            Flow {
                Layout.fillWidth: true
                Layout.maximumWidth: 860
                spacing: 8
                visible: playback.speedPossible
                Repeater {
                    model: [0.75, 1, 1.25, 1.5, 1.75, 2]
                    TextButton {
                        choice: true
                        required property var modelData
                        text: modelData === 1 ? qsTr("As recorded") : qsTr("%1\u00d7").arg(Number(modelData).toLocaleString(Qt.locale(), "f", 2).replace(/0+$/, "").replace(/[.,]$/, ""))
                        lit: Math.abs(playback.speed - modelData) < 0.001
                        onClicked: playback.setSpeed(modelData)
                    }
                }
                TextButton {
                    text: qsTr("Slower")
                    onClicked: playback.stepSpeedOf(false, -1)
                }
                TextButton {
                    text: qsTr("Faster")
                    onClicked: playback.stepSpeedOf(false, 1)
                }
            }
            Flow {
                Layout.fillWidth: true
                spacing: 8
                visible: playback.speedPossible
                TextButton {
                    text: qsTr("A semitone lower")
                    enabledNow: playback.pitch > -12
                    onClicked: playback.setPitch(playback.pitch - 1)
                }
                TextButton {
                    choice: true
                    text: qsTr("At its own pitch")
                    lit: playback.pitch === 0
                    onClicked: playback.setPitch(0)
                }
                TextButton {
                    text: qsTr("A semitone higher")
                    enabledNow: playback.pitch < 12
                    onClicked: playback.setPitch(playback.pitch + 1)
                }
            }
            Label2 {
                visible: playback.speedPossible && playback.speedOn
                Layout.fillWidth: true
                Layout.maximumWidth: 760
                wrapMode: Text.Wrap
                font.pixelSize: Theme.normal
                lineHeight: 1.2
                color: Theme.paper
                text: playback.speedWords
            }
            // Talk has a speed of its own, so that a book heard faster leaves the music as it is.
            Label2 {
                visible: playback.speedPossible
                Layout.topMargin: 6
                text: qsTr("Audiobooks and podcasts")
                color: Theme.paper
            }
            Flow {
                Layout.fillWidth: true
                Layout.maximumWidth: 860
                spacing: 8
                visible: playback.speedPossible
                Repeater {
                    model: [1, 1.25, 1.5, 1.75, 2, 2.5]
                    TextButton {
                        choice: true
                        required property var modelData
                        text: modelData === 1 ? qsTr("As recorded") : qsTr("%1\u00d7").arg(Number(modelData).toLocaleString(Qt.locale(), "f", 2).replace(/0+$/, "").replace(/[.,]$/, ""))
                        name: qsTr("Audiobooks and podcasts: %1").arg(text)
                        lit: Math.abs(playback.talkSpeed - modelData) < 0.001
                        onClicked: playback.setTalkSpeed(modelData)
                    }
                }
                TextButton {
                    text: qsTr("Slower")
                    name: qsTr("Audiobooks and podcasts slower")
                    onClicked: playback.stepSpeedOf(true, -1)
                }
                TextButton {
                    text: qsTr("Faster")
                    name: qsTr("Audiobooks and podcasts faster")
                    onClicked: playback.stepSpeedOf(true, 1)
                }
            }
            Label2 {
                visible: playback.speedPossible && playback.talkSpeedOn
                Layout.fillWidth: true
                Layout.maximumWidth: 760
                wrapMode: Text.Wrap
                font.pixelSize: Theme.normal
                lineHeight: 1.2
                color: Theme.paper
                text: playback.talkWords
            }
            Label2 {
                visible: page.explanations || !playback.speedPossible
                Layout.fillWidth: true
                Layout.maximumWidth: 760
                wrapMode: Text.Wrap
                font.pixelSize: Theme.normal
                lineHeight: 1.2
                text: playback.speedPossible
                      ? qsTr("Faster, a voice stays a voice and a chord a chord: what changes the speed keeps the pitch, and the other way round (Rubber Band does it). Meant for audiobooks, talks and practice; nothing so played is bit-perfect, DSD is made into PCM for it, and Dolby and DTS are decoded here instead of going to a receiver. Stations are heard as they come. Audiobooks and podcasts (an .m4b file, or a genre that says so) have a speed of their own. [ and ] change the speed of what plays, = goes back to as recorded and again to what was set.")
                      : qsTr("This build of Arietta has no Rubber Band, the library that changes speed and pitch.")
            }
            // What it does to what plays now, where that is not plain (Playback::soundNow).
            Label2 {
                Layout.fillWidth: true
                Layout.maximumWidth: 760
                visible: text.length > 0
                wrapMode: Text.Wrap
                font.pixelSize: Theme.normal
                lineHeight: 1.2
                text: playback.soundNow.speed || ""
                color: Theme.paper
            }

            Label2 {
                Layout.fillWidth: true
                Layout.maximumWidth: 760
                Layout.topMargin: 14
                wrapMode: Text.Wrap
                font.pixelSize: Theme.normal
                lineHeight: 1.2
                color: Theme.paper
                text: qsTr("The settings that follow belong to the output in use. Another output has its own: what suits headphones stays with the headphones.")
            }

            // Presets: named sets of this output's sound settings, here and under Output (Playback::presets).
            Label2 {
                Layout.topMargin: 28
                id: presetsHeading
                text: qsTr("Presets")
                caps: true
                font.pixelSize: Theme.normal
                color: Theme.paper
            }
            Label2 {
                Layout.fillWidth: true
                Layout.maximumWidth: 760
                wrapMode: Text.Wrap
                font.pixelSize: Theme.normal
                lineHeight: 1.2
                text: qsTr("Presets save ReplayGain and its target, EQ, crossfeed, correction, downmix, upsampling, resampling and DSD processing. Device permissions, volume, mono and passthrough stay as they are.")
            }
            Framed {
                shown: playback.presets.length > 0
                Repeater {
                    model: playback.presets
                    FramedRow {
                        id: presetRow
                        required property var modelData
                        property bool renaming: false
                        lit: modelData.inUse
                        Flow {
                            Layout.fillWidth: true
                            spacing: 8
                            TextButton {
                                visible: !presetRow.renaming
                                choice: true
                                text: presetRow.modelData.name
                                lit: presetRow.modelData.inUse
                                onClicked: playback.usePreset(presetRow.modelData.name)
                            }
                            Field {
                                id: presetName
                                visible: presetRow.renaming
                                least: 220
                                hint: qsTr("Another name for it")
                                onAccepted: {
                                    if (text.trim().length > 0) playback.renamePreset(presetRow.modelData.name, text)
                                    presetRow.renaming = false
                                }
                            }
                            TextButton {
                                text: presetRow.modelData.inUse ? qsTr("Save ReplayGain") : qsTr("Keep what is set now in it")
                                visible: (!presetRow.modelData.inUse || !presetRow.modelData.storesLevel) && !presetRow.renaming
                                onClicked: playback.updatePreset(presetRow.modelData.name)
                            }
                            TextButton {
                                text: presetRow.renaming ? qsTr("Leave the name") : qsTr("Rename")
                                onClicked: {
                                    presetRow.renaming = !presetRow.renaming
                                    if (presetRow.renaming) {
                                        presetName.text = presetRow.modelData.name
                                        presetName.forceActiveFocus()
                                    }
                                }
                            }
                            TextButton {
                                text: qsTr("Write to a file")
                                onClicked: {
                                    presetWriter.preset = presetRow.modelData.name
                                    presetWriter.open()
                                }
                            }
                            SureButton {
                                text: sure ? qsTr("Really take it away?") : qsTr("Take it away")
                                what: presetRow.modelData.name
                                onConfirmed: playback.removePreset(presetRow.modelData.name)
                            }
                        }
                        // What choosing it would change, setting by setting; or that it is what is set.
                        Label2 {
                            Layout.fillWidth: true
                            Layout.maximumWidth: 760
                            wrapMode: Text.Wrap
                            font.pixelSize: Theme.normal
                            lineHeight: 1.2
                            color: presetRow.modelData.inUse ? Theme.paper : Theme.dim
                            text: presetRow.modelData.inUse ? qsTr("In use: the settings are what it says.")
                                  : presetRow.modelData.changes.length === 0 ? qsTr("Would change nothing that is set now.")
                                  : qsTr("Would change: %1.").arg(presetRow.modelData.changes.join("; "))
                        }
                        Label2 {
                            visible: !presetRow.modelData.storesLevel
                            text: qsTr("This preset leaves ReplayGain unchanged. Update it to save the current mode and target.")
                            Layout.fillWidth: true
                            Layout.maximumWidth: 760
                            wrapMode: Text.Wrap
                        }
                        Repeater {
                            model: presetRow.modelData.missing
                            Label2 {
                                required property string modelData
                                Layout.fillWidth: true
                                Layout.maximumWidth: 760
                                wrapMode: Text.Wrap
                                font.pixelSize: Theme.normal
                                lineHeight: 1.2
                                color: Theme.signal
                                text: modelData
                            }
                        }
                    }
                }
            }
            Flow {
                Layout.fillWidth: true
                spacing: 8
                Field {
                    id: newPreset
                    least: 240
                    hint: qsTr("A name for what is set now")
                    onAccepted: if (text.trim().length > 0 && playback.keepPreset(text)) text = ""
                }
                TextButton {
                    text: qsTr("Keep as a preset")
                    strong: newPreset.text.trim().length > 0
                    enabledNow: newPreset.text.trim().length > 0
                    onClicked: if (enabledNow && playback.keepPreset(newPreset.text)) newPreset.text = ""
                }
                TextButton { text: qsTr("Take one in from a file"); onClicked: presetChooser.open() }
            }

            // The equaliser: a correction curve for headphones or loudspeakers, from a file.
            Label2 {
                Layout.topMargin: 28
                text: qsTr("Equaliser")
                caps: true
                font.pixelSize: Theme.normal
                color: Theme.paper
            }
            Flow {
                Layout.fillWidth: true
                spacing: 8
                TextButton { choice: true; text: qsTr("Off"); lit: playback.eqName.length === 0; onClicked: playback.chooseEq("") }
                Repeater {
                    model: playback.eqProfiles
                    TextButton {
                        choice: true
                        required property string modelData
                        text: modelData
                        lit: playback.eqName === modelData
                        onClicked: playback.chooseEq(modelData)
                    }
                }
                TextButton { text: qsTr("Load a profile"); onClicked: eqChooser.open() }
                TextButton {
                    text: qsTr("Make a new one")
                    onClicked: if (playback.newEq(ApplicationWindow.window.freeEqName())) ApplicationWindow.window.openEq()
                }
                TextButton { visible: playback.eqName.length > 0; text: qsTr("Change it"); strong: true; onClicked: ApplicationWindow.window.openEq() }
                SureButton {
                    // Its file goes, filters made by hand and all: a second press first.
                    visible: playback.eqName.length > 0
                    text: sure ? qsTr("Really forget it?") : qsTr("Forget this one")
                    what: playback.eqName
                    onConfirmed: playback.removeEq(playback.eqName)
                }
                Field {
                    visible: playback.eqName.length > 0
                    least: 200
                    hint: qsTr("Another name for it")
                    onAccepted: {
                        if (text.trim().length > 0) playback.renameEq(playback.eqName, text)
                        text = ""
                    }
                }
            }
            // What the profile in use does, and faintly the other profiles kept for the same
            // headphones (AutoEq's measurements by different people: the name before " (" in
            // common), so that a click on each shows how they differ.
            EqCurve {
                id: eqCurve
                Layout.fillWidth: true
                Layout.maximumWidth: 760
                Layout.topMargin: 4
                visible: playback.eqName.length > 0
                others: {
                    const base = name => name.split(" (")[0].trim().toLowerCase()
                    const mine = base(playback.eqName)
                    return playback.eqProfiles.filter(name => name !== playback.eqName && base(name) === mine)
                }
            }
            Label2 {
                Layout.fillWidth: true
                Layout.maximumWidth: 760
                visible: playback.eqName.length > 0
                wrapMode: Text.Wrap
                font.pixelSize: Theme.normal
                lineHeight: 1.2
                text: eqCurve.others.length === 0 ? qsTr("What \"%1\" does, from 20 Hz to 20 kHz.").arg(playback.eqName)
                      : qsTr("In colour what \"%1\" does, from 20 Hz to 20 kHz; faint, the other %n profile(s) you keep for the same headphones. Choose one above to hear it and see it in colour.", "", eqCurve.others.length).arg(playback.eqName)
            }
            Label2 {
                visible: page.explanations
                Layout.fillWidth: true
                Layout.maximumWidth: 760
                wrapMode: Text.Wrap
                font.pixelSize: Theme.normal
                lineHeight: 1.2
                text: (playback.eqName.length === 0 ? qsTr("Off: nothing is filtered.")
                       : qsTr("Everything that plays goes through \"%1\", a little lower where the profile raises something, so that it cannot clip. DSD is converted to PCM for it.").arg(playback.eqName))
                      + qsTr(" A profile is a text file as Equalizer APO and the AutoEq project write them (for headphones: the file called ParametricEQ.txt).")
            }
            // A profile for one's headphones from the AutoEq project (headphone_lookup.h): only when asked.
            Flow {
                Layout.fillWidth: true
                Layout.topMargin: 8
                spacing: 8
                Field {
                    id: headphoneWords
                    least: 320
                    hint: qsTr("Your headphones' name")
                    onAccepted: headphones.search(text)
                }
                TextButton {
                    text: qsTr("Look up your headphones")
                    enabled: headphoneWords.text.trim().length > 0 && !headphones.busy
                    onClicked: headphones.search(headphoneWords.text)
                }
            }
            Label2 {
                Layout.fillWidth: true
                Layout.maximumWidth: 760
                visible: headphones.said.length > 0
                wrapMode: Text.Wrap
                font.pixelSize: Theme.normal
                lineHeight: 1.2
                color: headphones.failed ? Theme.signal : Theme.paper
                text: headphones.said
            }
            Flow {
                Layout.fillWidth: true
                Layout.maximumWidth: 1000
                visible: headphones.results.length > 0
                spacing: 8
                Repeater {
                    model: headphones.results
                    TextButton {
                        required property var modelData
                        text: qsTr("%1 · measured by %2 (%3)").arg(modelData.name).arg(modelData.measurer).arg(modelData.rig)
                        enabled: !headphones.busy
                        onClicked: headphones.take(modelData.index)
                    }
                }
            }
            Label2 {
                Layout.fillWidth: true
                Layout.maximumWidth: 760
                visible: headphones.more > 0
                wrapMode: Text.Wrap
                font.pixelSize: Theme.normal
                lineHeight: 1.2
                text: qsTr("And %n more: type more of the name.", "", headphones.more)
            }
            Label2 {
                Layout.fillWidth: true
                Layout.maximumWidth: 760
                wrapMode: Text.Wrap
                font.pixelSize: Theme.normal
                lineHeight: 1.2
                color: Theme.dim
                text: qsTr("Looking up asks the AutoEq project on GitHub for its list of the headphones it has profiles for (under a megabyte, once a day at most); your words are looked for in that list here, and only the profile you choose is fetched. It is kept among your profiles, to change as any other. The same model measured by different people gives different profiles; each is a starting point.")
            }

            TextButton {
                Layout.topMargin: 28
                text: qsTr("Mix stereo to mono")
                choice: true
                lit: playback.mono
                onClicked: playback.setMono(!playback.mono)
            }
            Label2 {
                Layout.fillWidth: true
                Layout.maximumWidth: 760
                wrapMode: Text.Wrap
                font.pixelSize: Theme.normal
                lineHeight: 1.2
                text: qsTr("Hear both channels in either ear. Arietta averages left and right, including after a downmix to stereo. DSD is converted to PCM for this. The choice stays with this output even when you change presets.")
            }
            // Crossfeed: for headphones, gives each ear some of the other channel, as loudspeakers do.
            Label2 {
                Layout.topMargin: 28
                text: qsTr("Crossfeed for headphones")
                caps: true
                font.pixelSize: Theme.normal
                color: Theme.paper
            }
            Flow {
                Layout.fillWidth: true
                spacing: 8
                Repeater {
                    model: [{ word: qsTr("Off"), strength: 0 }, { word: qsTr("Light"), strength: 1 }, { word: qsTr("Medium"), strength: 2 }, { word: qsTr("Strong"), strength: 3 }]
                    TextButton {
                        choice: true
                        required property var modelData
                        text: modelData.word
                        lit: playback.crossfeed === modelData.strength
                        onClicked: playback.setCrossfeed(modelData.strength)
                    }
                }
            }
            Label2 {
                visible: page.explanations
                Layout.fillWidth: true
                Layout.maximumWidth: 760
                wrapMode: Text.Wrap
                font.pixelSize: Theme.normal
                lineHeight: 1.2
                text: (playback.crossfeed === 0 ? qsTr("Crossfeed is off.")
                       : qsTr("Each ear also hears the low notes of the other channel, a little softer and a third of a millisecond later, as it would from loudspeakers. What is in the middle is not changed. DSD is converted to PCM for it."))
                      + qsTr(" For recordings that tire on headphones because an instrument sits on one side only. Not for loudspeakers.")
            }

            // Mixing down: where the output has fewer loudspeakers than the music has channels.
            Label2 {
                Layout.topMargin: 28
                text: qsTr("Downmix: mixing down")
                caps: true
                font.pixelSize: Theme.normal
                color: Theme.paper
            }
            GridLayout {
                columns: 2
                columnSpacing: 18
                rowSpacing: 8
                Label2 { text: qsTr("The centre") }
                Flow {
                    Layout.fillWidth: true
                    spacing: 8
                    Repeater {
                        model: [{ word: "-3 dB", db: -3 }, { word: "-4.5 dB", db: -4.5 }, { word: "-6 dB", db: -6 }]
                        TextButton {
                            choice: true
                            required property var modelData
                            text: modelData.word
                            lit: playback.mixCentre === modelData.db
                            onClicked: playback.setMixLevels(modelData.db, playback.mixSurrounds, playback.mixLfe)
                        }
                    }
                }
                Label2 { text: qsTr("The surrounds") }
                Flow {
                    Layout.fillWidth: true
                    spacing: 8
                    Repeater {
                        model: [{ word: "-3 dB", db: -3 }, { word: "-6 dB", db: -6 }, { word: qsTr("Left out"), db: -100 }]
                        TextButton {
                            choice: true
                            required property var modelData
                            text: modelData.word
                            lit: playback.mixSurrounds === modelData.db
                            onClicked: playback.setMixLevels(playback.mixCentre, modelData.db, playback.mixLfe)
                        }
                    }
                }
                Label2 { text: qsTr("The bass channel") }
                Flow {
                    Layout.fillWidth: true
                    spacing: 8
                    TextButton { choice: true; text: qsTr("Left out"); lit: !playback.mixLfe; onClicked: playback.setMixLevels(playback.mixCentre, playback.mixSurrounds, false) }
                    TextButton { choice: true; text: qsTr("Mixed in"); lit: playback.mixLfe; onClicked: playback.setMixLevels(playback.mixCentre, playback.mixSurrounds, true) }
                }
            }
            Label2 {
                visible: page.explanations
                Layout.fillWidth: true
                Layout.maximumWidth: 760
                wrapMode: Text.Wrap
                font.pixelSize: Theme.normal
                lineHeight: 1.2
                text: qsTr("Where this output has fewer loudspeakers than the music has channels (5.1 to stereo headphones or a stereo DAC), Arietta mixes them down itself: the centre to left and right, a surround to the front on its side, at these levels. ")
                      + qsTr("The bass channel is left out as the standards advise (it is meant for a subwoofer, 10 dB up); mixed in, it goes to the front loudspeakers at -3 dB each. The whole mix is lowered so far that it cannot clip, and the path line says what was done.")
            }

            // A correction filter: what a measuring program worked out for a room, as impulse responses.
            Label2 {
                Layout.topMargin: 28
                text: qsTr("Convolution: correction filter")
                caps: true
                font.pixelSize: Theme.normal
                color: Theme.paper
            }
            Flow {
                Layout.fillWidth: true
                spacing: 8
                TextButton { choice: true; text: qsTr("Off"); lit: playback.correctionName.length === 0; onClicked: playback.chooseCorrection("") }
                Repeater {
                    model: playback.corrections
                    TextButton {
                        choice: true
                        required property string modelData
                        text: modelData
                        lit: playback.correctionName === modelData
                        onClicked: playback.chooseCorrection(modelData)
                    }
                }
                TextButton { text: qsTr("Load a filter"); onClicked: correctionChooser.open() }
                SureButton {
                    visible: playback.correctionName.length > 0
                    text: sure ? qsTr("Really forget it?") : qsTr("Forget this one")
                    what: playback.correctionName
                    onConfirmed: playback.removeCorrection(playback.correctionName)
                }
                Field {
                    visible: playback.correctionName.length > 0
                    least: 200
                    hint: qsTr("Another name for it")
                    onAccepted: {
                        if (text.trim().length > 0) playback.renameCorrection(playback.correctionName, text)
                        text = ""
                    }
                }
            }
            Label2 {
                visible: page.explanations
                Layout.fillWidth: true
                Layout.maximumWidth: 760
                wrapMode: Text.Wrap
                font.pixelSize: Theme.normal
                lineHeight: 1.2
                text: (playback.correctionName.length === 0 ? qsTr("Off: nothing is filtered.")
                       : qsTr("Everything that plays goes through \"%1\", lower by as much as the filter raises anything. DSD is converted to PCM for it.").arg(playback.correctionName))
                      + qsTr(" A filter is what a program that measures a room and its loudspeakers writes: impulse responses as audio files (WAV). Choose one file, or all that belong together: one per channel (named left and right, or L and R), and the same again for other sample rates.")
            }
        }

        AboutPart {
            Layout.fillWidth: true
            Layout.minimumWidth: 0
            readonly property string searchPart: "about"
            visible: page.tab === searchPart
        }
    }
    }
}
