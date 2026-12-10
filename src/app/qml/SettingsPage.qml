// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Dialogs
import QtQuick.Layouts

// Where the music is, the scan, the window and the desktop, and where the sound goes, in four parts.
Item {
    id: page
    readonly property string heading: qsTr("Settings")
    // Which part is shown (General, Library, Output, Sound): kept, so that the part left is the part found again.
    property string tab: ["general", "library", "output", "sound"].indexOf(playback.setting("settingsTab", "general")) >= 0 ? playback.setting("settingsTab", "general") : "general"
    onTabChanged: {
        playback.setSetting("settingsTab", tab)
        flick.contentY = 0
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

    FolderDialog {
        id: chooser
        title: qsTr("Where is your music?")
        onAccepted: library.addFolder(selectedFolder)
    }
    FileDialog {
        id: playerChooser
        title: qsTr("Another player's record")
        nameFilters: [qsTr("Records of players (*.db *.sql *.xml)"), qsTr("All files (*)")]
        onAccepted: library.lookAtPlayer(selectedFile)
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
    // The page is longer than a small window: it scrolls as a whole.
    Flickable {
        id: flick
        anchors.fill: parent
        anchors.margins: 24
        contentHeight: column.implicitHeight
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }
    ColumnLayout {
        id: column
        width: flick.width - 12
        spacing: 12

        // The settings in four parts, one shown at a time; the part last looked at is kept.
        RowLayout {
            spacing: 8
            Repeater {
                model: [{ key: "general", name: qsTr("General") }, { key: "library", name: qsTr("Library") },
                        { key: "output", name: qsTr("Output") }, { key: "sound", name: qsTr("Sound") }]
                TextButton {
                    required property var modelData
                    text: modelData.name
                    role: Accessible.PageTab
                    lit: page.tab === modelData.key
                    onClicked: page.tab = modelData.key
                }
            }
        }

        ColumnLayout {
            Layout.fillWidth: true
            spacing: 12
            visible: page.tab === "general"
            // The window: its language, and how large its words are.
            Label2 {
                Layout.topMargin: 18
                text: qsTr("The window")
                caps: true
                color: Theme.signal
            }
            RowLayout {
                spacing: 8
                Label2 { text: qsTr("Language"); Layout.preferredWidth: 260 }
                Choice {
                    name: qsTr("Language")
                    lights: false
                    options: [{ value: "", text: qsTr("As the system's (%1)").arg(languages.systemsName) }].concat(languages.offered.map(l => ({ value: l.code, text: l.name })))
                    value: languages.chosen
                    onChosen: value => languages.choose(value)
                }
            }
            RowLayout {
                spacing: 8
                Label2 { text: qsTr("Text size"); Layout.preferredWidth: 260 }
                Repeater {
                    model: [{ word: qsTr("Usual"), scale: 1.0 }, { word: qsTr("A little larger"), scale: 1.15 }, { word: qsTr("Large"), scale: 1.3 }, { word: qsTr("Largest"), scale: 1.5 }]
                    TextButton {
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
                spacing: 12
                Label2 {
                    Layout.maximumWidth: 640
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
            RowLayout {
                spacing: 8
                Label2 { text: qsTr("Contrast"); Layout.preferredWidth: 260 }
                TextButton { text: qsTr("Usual"); lit: !Theme.more; onClicked: page.contrast(false) }
                TextButton { text: qsTr("More"); lit: Theme.more; onClicked: page.contrast(true) }
            }
            // The mini player (MiniPlayer.qml): shown in this window's place, and kept above the
            // other windows where a program may ask for that (desktop.h).
            RowLayout {
                spacing: 8
                Label2 { text: qsTr("The mini player"); Layout.preferredWidth: 260 }
                TextButton { text: qsTr("Show it"); onClicked: desktop.mini = true }
            }
            RowLayout {
                spacing: 8
                Label2 { text: qsTr("Above other windows"); Layout.preferredWidth: 260 }
                TextButton { text: qsTr("Off"); lit: !desktop.miniAbove; onClicked: desktop.miniAbove = false }
                TextButton { text: qsTr("On"); lit: desktop.miniAbove; enabledNow: desktop.abovePossible; onClicked: desktop.miniAbove = true }
            }
            Label2 {
                Layout.fillWidth: true
                Layout.maximumWidth: 860
                wrapMode: Text.Wrap
                text: qsTr("A small window with what plays, its keys and the place in it, in place of this one: Ctrl+M or \"mini\" in the bar. Ctrl+M again, or closing it, brings this window back; Arietta starts in whichever of the two was shown last.")
                      + " " + (desktop.abovePossible ? qsTr("Kept above other windows, it stays in view while you work in another program.")
                               : qsTr("On this desktop a program cannot ask for its window to stay above the others (Wayland leaves that to the desktop itself): the desktop's own menu of the window has it (KDE Plasma: Alt+F3, More Actions, Keep Above Others; GNOME: Alt+Space, Always on Top)."))
            }

            // Arietta's manners on the desktop: all off until switched on.
            Label2 {
                Layout.topMargin: 18
                text: qsTr("On the desktop")
                caps: true
                color: Theme.signal
            }
            RowLayout {
                spacing: 8
                Label2 { text: qsTr("A note when a track begins"); Layout.preferredWidth: 260 }
                TextButton { text: qsTr("Off"); lit: !desktop.notes; onClicked: desktop.notes = false }
                TextButton { text: qsTr("On"); lit: desktop.notes; enabledNow: desktop.notesPossible; onClicked: desktop.notes = true }
            }
            RowLayout {
                spacing: 8
                Label2 { text: qsTr("An icon in the panel"); Layout.preferredWidth: 260 }
                TextButton { text: qsTr("Off"); lit: !desktop.tray; onClicked: desktop.tray = false }
                TextButton { text: qsTr("On"); lit: desktop.tray; onClicked: desktop.tray = true }
            }
            RowLayout {
                spacing: 8
                Label2 { text: qsTr("When the window is closed"); Layout.preferredWidth: 260 }
                TextButton { text: qsTr("Arietta ends"); lit: !desktop.keepRunning; onClicked: desktop.keepRunning = false }
                TextButton { text: qsTr("The music plays on"); lit: desktop.keepRunning; onClicked: desktop.keepRunning = true }
            }
            Label2 {
                Layout.fillWidth: true
                Layout.maximumWidth: 860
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
            Label2 { text: qsTr("Playing"); caps: true; color: Theme.signal; Layout.topMargin: 18 }
            RowLayout {
                spacing: 8
                Label2 { text: qsTr("A long track left in the middle"); Layout.preferredWidth: 260 }
                TextButton { text: qsTr("Begins again"); lit: !page.goOn; onClicked: page.setGoOn(false) }
                TextButton { text: qsTr("Goes on where it was left"); lit: page.goOn; onClicked: page.setGoOn(true) }
            }
            Label2 {
                Layout.fillWidth: true
                Layout.maximumWidth: 860
                wrapMode: Text.Wrap
                text: page.goOn ? qsTr("A track of twenty minutes or more (five for an audiobook, a podcast or speech) that you left more than half a minute from either end goes on where you left it when you start it yourself again; not when it comes up after the track before it. \"Previous\" takes it back to its beginning.")
                      : qsTr("Every track begins at its beginning.")
            }

            // Arietta from a phone: a page in the phone's browser that shows what plays and tells this Arietta what to do.
            Label2 { text: qsTr("From a phone"); caps: true; color: Theme.signal; Layout.topMargin: 18 }
            RowLayout {
                spacing: 8
                TextButton { text: qsTr("Off"); lit: !remote.on; onClicked: remote.on = false }
                TextButton { text: qsTr("On"); lit: remote.on; onClicked: remote.on = true }
            }
            Label2 {
                Layout.fillWidth: true
                Layout.maximumWidth: 860
                wrapMode: Text.Wrap
                text: !remote.on ? qsTr("Off: nothing of Arietta can be reached from the network. On, a phone on the same network shows what plays and the library in its browser and is the remote: the music is played here, by this Arietta, to the output chosen (a player on the network too).")
                      : remote.problem.length > 0 ? remote.problem
                      : remote.addresses.length === 0 ? qsTr("This computer is on no network a phone could come from.")
                      : qsTr("On the phone, open %1 in the browser (the phone must be on the same network), and type these figures there when it asks:").arg(remote.addresses.join("  " + qsTr("or") + "  "))
            }
            RowLayout {
                visible: remote.on && remote.addresses.length > 0
                spacing: 14
                Text {
                    textFormat: Text.PlainText
                    text: remote.code
                    color: Theme.paper
                    font.family: Theme.face
                    font.pixelSize: Theme.huge
                    font.letterSpacing: 4
                }
                TextButton { text: qsTr("Other figures"); onClicked: remote.newCode() }
                TextButton {
                    text: qsTr("Forget the %n phone(s) that were let in", "", remote.phones)
                    visible: remote.phones > 0
                    onClicked: remote.forgetPhones()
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
                        c.fillStyle = Theme.paper
                        c.fillRect(0, 0, width, height)
                        c.fillStyle = Theme.night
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
                    wrapMode: Text.Wrap
                    text: qsTr("Or point the phone's camera at this code: it opens the page with the figures, and the phone is let in.")
                }
            }
            Label2 {
                visible: remote.on
                Layout.fillWidth: true
                Layout.maximumWidth: 860
                wrapMode: Text.Wrap
                text: qsTr("A phone is let in once and keeps a key from then on; the figures change with every phone. It is the same port as for players on the network (19870), so the same line for a firewall lets phones in. The page is plain HTTP and for your own network only: who comes from elsewhere is turned away. Put on the phone's home screen (\u201cAdd to Home screen\u201d in its browser), the page opens as an app of its own; on an iPhone it then asks for figures once more.")
            }

            // What was listened to, to the listener's own ListenBrainz account: nothing until a token is given.
            Label2 { text: qsTr("ListenBrainz"); caps: true; color: Theme.signal; Layout.topMargin: 18 }
            Label2 {
                Layout.fillWidth: true
                Layout.maximumWidth: 860
                wrapMode: Text.Wrap
                text: listenbrainz.on
                      ? (listenbrainz.user.length > 0 ? qsTr("What you listen to goes to the account of %1 at listenbrainz.org: a track once half of it or four minutes were heard, with its names, its length and the catalogue's ids its tags hold. Radio is not sent.").arg(listenbrainz.user)
                                                      : qsTr("What you listen to goes to your account at listenbrainz.org: a track once half of it or four minutes were heard, with its names, its length and the catalogue's ids its tags hold. Radio is not sent."))
                        + (listenbrainz.waiting > 0 ? " " + qsTr("%n listen(s) wait to be sent.", "", listenbrainz.waiting) : "")
                      : qsTr("Off: nothing is sent. With your token from listenbrainz.org (Settings, User token), what you listen to goes to your own account there, for your statistics and its recommendations: a track once half of it or four minutes were heard. What is heard while the computer is offline is sent later.")
            }
            RowLayout {
                spacing: 8
                visible: !listenbrainz.on
                Field {
                    id: tokenField
                    Layout.preferredWidth: 360
                    hint: qsTr("your user token")
                    onAccepted: listenbrainz.connectWith(text)
                }
                TextButton {
                    text: qsTr("Connect")
                    enabledNow: !listenbrainz.busy && tokenField.text.length > 0
                    onClicked: if (enabledNow) listenbrainz.connectWith(tokenField.text)
                }
            }
            RowLayout {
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
                Layout.maximumWidth: 860
                wrapMode: Text.Wrap
                text: listenbrainz.said
                color: listenbrainz.failed ? Theme.signal : Theme.dim
            }
            // Programs of the listener's own in the menus of tracks and albums (tools.h).
            Label2 { text: qsTr("Programs in the menus"); caps: true; color: Theme.signal; Layout.topMargin: 18 }
            Label2 {
                Layout.fillWidth: true
                Layout.maximumWidth: 860
                wrapMode: Text.Wrap
                text: qsTr("A program named here is in the menu of every track and album (\"Open in …\"): a tag editor, a program that shows the sound's spectrum, one of your own. In its command, %f is the file (of an album, its first), %F every file, %d the folder; a command that names none gets the files at its end. Quotes keep spaces in a word. It is run directly, never through a shell.")
            }
            Repeater {
                model: page.tools
                RowLayout {
                    required property var modelData
                    required property int index
                    spacing: 8
                    Label2 { text: modelData.name; Layout.preferredWidth: 180; elide: Text.ElideRight }
                    Label2 { text: modelData.command; color: Theme.dim; Layout.preferredWidth: 420; elide: Text.ElideRight }
                    TextButton {
                        text: qsTr("Remove")
                        name: qsTr("Remove %1 from the menus").arg(modelData.name)
                        onClicked: {
                            const list = page.tools.slice()
                            list.splice(index, 1)
                            page.setTools(list)
                        }
                    }
                }
            }
            RowLayout {
                spacing: 8
                Field {
                    id: toolName
                    Layout.preferredWidth: 180
                    hint: qsTr("its name in the menu")
                }
                Field {
                    id: toolCommand
                    Layout.preferredWidth: 420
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
            Label2 { text: qsTr("Keys"); caps: true; color: Theme.signal; Layout.topMargin: 18 }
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
                    [qsTr("Ctrl+M"), qsTr("the mini player in place of this window, and back")],
                    [qsTr("Ctrl+K"), qsTr("karaoke: the song's words over the whole window, and back; F11 there for the whole screen")],
                    [qsTr("Escape, Alt+Left"), qsTr("back")],
                    [qsTr("Ctrl+click, Shift+click, Shift+arrows, Ctrl+A"), qsTr("several tracks of a list chosen; Escape, none; Ctrl+Space, one more or less")],
                    [qsTr("Tab, arrows, Enter"), qsTr("everything else; the Menu key or Shift+F10 opens a row's menu")],
                    [qsTr("Ctrl+Q"), qsTr("quit")]
                ]
                RowLayout {
                    required property var modelData
                    spacing: 8
                    Label2 { text: modelData[0]; Layout.preferredWidth: 260 }
                    Label2 { text: modelData[1]; color: Theme.dim; Layout.maximumWidth: 600; wrapMode: Text.Wrap }
                }
            }
        }

        ColumnLayout {
            Layout.fillWidth: true
            spacing: 12
            visible: page.tab === "library"
            Label2 { text: qsTr("Folders with music"); caps: true; color: Theme.signal }
            Label2 {
                visible: library.folders.length === 0
                text: qsTr("None yet. Your files are only read, never changed.")
            }
            Repeater {
                model: library.folders
                RowLayout {
                    required property string modelData
                    Layout.fillWidth: true
                    spacing: 12
                    Text {
                        textFormat: Text.PlainText
                        Layout.fillWidth: true
                        text: modelData
                        color: Theme.paper
                        font.pixelSize: Theme.normal
                        elide: Text.ElideMiddle
                    }
                    TextButton { text: qsTr("Take out"); enabledNow: !library.scanning; onClicked: library.removeFolder(modelData) }
                }
            }
            RowLayout {
                Layout.topMargin: 6
                spacing: 8
                TextButton { text: qsTr("Add a folder"); strong: true; onClicked: chooser.open() }
                TextButton { text: qsTr("Scan again"); enabledNow: !library.scanning && library.folders.length > 0; onClicked: library.rescan() }
            }
            Label2 {
                Layout.fillWidth: true
                Layout.maximumWidth: 860
                Layout.topMargin: 6
                text: library.scanText
                color: library.scanning ? Theme.signal : Theme.dim
                wrapMode: Text.Wrap
            }
            Label2 {
                Layout.fillWidth: true
                Layout.maximumWidth: 860
                visible: text.length > 0
                text: library.watchText
                wrapMode: Text.Wrap
            }
            Label2 {
                Layout.topMargin: 18
                text: qsTr("The library")
                caps: true
                color: Theme.signal
            }
            Label2 { text: library.empty ? qsTr("Nothing in it yet") : library.summary; color: Theme.paper }

            // Servers of the listener's own (servers.h): asked only once added.
            Label2 { text: qsTr("Servers of your own"); caps: true; color: Theme.signal; Layout.topMargin: 18 }
            Label2 {
                Layout.fillWidth: true
                Layout.maximumWidth: 860
                wrapMode: Text.Wrap
                text: qsTr("Music on a server of your own, Jellyfin or one that speaks the Subsonic API (Navidrome, Gonic, Airsonic, Ampache and others), shown under \u201cServer\u201d beside the library and played as the files it holds, untranscoded. Arietta asks the server for what you look at and play, and tells it what was heard so that it counts the plays. Your password is not kept, only the token the server gives or one made from the password (unless a Subsonic server takes no tokens; then the password has to be kept).")
            }
            Repeater {
                model: servers.kept
                RowLayout {
                    id: serverRow
                    required property string key
                    required property string name
                    required property string address
                    required property string user
                    spacing: 8
                    Label2 { text: serverRow.name; Layout.preferredWidth: 180; elide: Text.ElideRight; color: Theme.paper }
                    Label2 { text: qsTr("%1 as %2").arg(serverRow.address).arg(serverRow.user); color: Theme.dim; Layout.preferredWidth: 420; elide: Text.ElideMiddle }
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
                        Layout.preferredWidth: 200
                        hint: qsTr("Another name for it")
                        onAccepted: {
                            if (text.trim().length > 0) servers.rename(serverRow.key, text)
                            text = ""
                        }
                    }
                }
            }
            RowLayout {
                spacing: 8
                Field {
                    id: serverAddress
                    Layout.preferredWidth: 300
                    hint: qsTr("its address: http://192.168.1.10:4533")
                    onAccepted: serverUser.take()
                }
                Field {
                    id: serverUser
                    Layout.preferredWidth: 160
                    hint: qsTr("your name there")
                    onAccepted: serverPassword.take()
                }
                Field {
                    id: serverPassword
                    Layout.preferredWidth: 160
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
                Layout.maximumWidth: 860
                wrapMode: Text.Wrap
                text: servers.said
                color: servers.failed ? Theme.signal : Theme.dim
            }

            // What another player kept: ratings, how often each file was played, playlists.
            Label2 {
                Layout.topMargin: 18
                text: qsTr("From another player")
                caps: true
                color: Theme.signal
            }
            Label2 {
                Layout.fillWidth: true
                Layout.maximumWidth: 860
                wrapMode: Text.Wrap
                text: qsTr("Ratings, play counts and playlists that another player kept: Strawberry, Clementine, Rhythmbox, Kodi, the stickers of MPD, or the library list iTunes and MusicBee write. Its record is only read. A track rated here keeps its rating; plays are added, and taking in the same record again adds only what was played there since.")
            }
            RowLayout {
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
                Layout.maximumWidth: 860
                wrapMode: Text.Wrap
                color: state === "failed" ? Theme.signal : Theme.paper
                text: state === "reading" ? qsTr("Reading what it kept…")
                      : state === "taking" ? qsTr("Taking it in…")
                      : ((state === "plan" ? qsTr("What taking in the record of %1 would do:").arg(library.playerImport.player)
                          : state === "done" ? qsTr("Taken in from %1:").arg(library.playerImport.player) : "")
                         + (state === "failed" ? "" : "\n") + (library.playerImport.lines || []).join("\n"))
            }
            RowLayout {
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
                Layout.topMargin: 18
                text: qsTr("Ratings in the files")
                caps: true
                color: Theme.signal
            }
            Label2 {
                Layout.fillWidth: true
                Layout.maximumWidth: 860
                wrapMode: Text.Wrap
                text: qsTr("Ratings that other programs wrote into the files themselves are taken when the files are read. The library's ratings can be written into the files as well, where other players look for them; each file is written as a copy that is checked, tags and audio, before it takes the file's place.")
            }
            RowLayout {
                spacing: 12
                visible: page.ratingsUnread > 0 && !library.scanning
                Label2 {
                    Layout.maximumWidth: 640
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
                Layout.maximumWidth: 860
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
            RowLayout {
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
            visible: page.tab === "output"
            RowLayout {
                Layout.topMargin: 18
                spacing: 14
                Label2 { text: qsTr("Where the sound goes"); caps: true; color: Theme.signal }
                Label2 { visible: playback.listingOutputs; text: qsTr("asking the sound system") }
                Label2 {
                    visible: !playback.listingOutputs
                    text: qsTr("look again")
                    caps: true
                    color: againArea.containsMouse ? Theme.signal : Theme.dim
                    Accessible.ignored: true
                    Press { id: againArea; anchors.margins: -6; ring: 4; name: qsTr("Look for outputs again"); onActivated: playback.listOutputs() }
                }
                // For a fault on the device: what Arietta, the sound system and the driver know of it.
                Label2 {
                    text: qsTr("report about the one in use")
                    caps: true
                    color: reportArea.containsMouse ? Theme.signal : Theme.dim
                    Accessible.ignored: true
                    Press { id: reportArea; anchors.margins: -6; ring: 4; name: qsTr("Report about the output in use"); onActivated: ApplicationWindow.window.openReport() }
                }
            }
            ListView {
                id: outputList
                Layout.fillWidth: true
                Layout.preferredHeight: contentHeight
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
                    width: outputList.width
                    height: 50
                    color: outputArea.containsMouse ? Theme.raised : "transparent"
                    // The two bars of the mark, lit for the one in use.
                    Column {
                        x: 6
                        anchors.verticalCenter: parent.verticalCenter
                        spacing: 3
                        Repeater {
                            model: 2
                            Rectangle { width: 12; height: 3; color: row.chosen ? Theme.signal : Theme.line }
                        }
                    }
                    Column {
                        x: 32
                        width: parent.width - 44 - (forget.visible ? forget.width + 12 : 0)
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
                        Label2 { width: parent.width; text: row.detail }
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
                    // A player the listener named by its address is kept until they take it out.
                    TextButton {
                        id: forget
                        visible: row.added
                        anchors.right: parent.right
                        anchors.rightMargin: 6
                        anchors.verticalCenter: parent.verticalCenter
                        text: qsTr("Take out")
                        name: qsTr("Take out %1").arg(row.name)
                        onClicked: playback.forgetPlayer(row.outputId)
                    }
                }
            }
            // Players on the network (receivers, streamers, loudspeakers that play what they are told to fetch).
            Label2 {
                Layout.fillWidth: true
                Layout.maximumWidth: 860
                Layout.topMargin: 6
                wrapMode: Text.Wrap
                text: qsTr("A player on the network (a receiver, a streamer, a loudspeaker or television with Google Cast or AirPlay) is in the list when it answers. Chosen, it plays what Arietta plays: Arietta sends the sound from this computer, so this computer stays on. ")
                      + qsTr("The player keeps its own volume: turn it down before the first try. A jump or another track is heard a few seconds late there. DSD goes out as DSD if the player says it takes DSD files (and then has no volume of Arietta's), else as PCM. What the player does with the sound cannot be checked, so the mark's bars stay unlit. ")
                      + qsTr("Google Cast devices are sent up to 96 kHz and 24 bits, AirPlay receivers 44.1 kHz and 16 bits (more is resampled and dithered), and those by the first AirPlay's way, which most of them take: one that takes AirPlay 2 alone is not listed.")
            }
            RowLayout {
                Layout.fillWidth: true
                Layout.maximumWidth: 860
                spacing: 8
                Field {
                    id: playerAddress
                    Layout.fillWidth: true
                    hint: qsTr("a player that is not in the list: its address on the network, like 192.168.1.20")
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
            Label2 {
                Layout.fillWidth: true
                Layout.maximumWidth: 860
                wrapMode: Text.Wrap
                text: qsTr("If a player is not found by itself, or is told to play and stays silent, a firewall on this computer is the usual reason: it must let the local network in at port 19870 (with ufw: sudo ufw allow from 192.168.1.0/24 to any port 19870, with your own network's numbers).")
            }
        }

        ColumnLayout {
            Layout.fillWidth: true
            spacing: 12
            visible: page.tab === "output"
            Label2 {
                Layout.fillWidth: true
                Layout.maximumWidth: 860
                Layout.topMargin: 14
                wrapMode: Text.Wrap
                color: Theme.paper
                text: qsTr("The settings that follow belong to the output in use. Another output has its own: what suits headphones stays with the headphones.")
            }

            // Upsampling, and the filter that does it (and every other change of rate Arietta makes).
            Label2 {
                Layout.topMargin: 18
                text: qsTr("Upsampling")
                caps: true
                color: Theme.signal
            }
            RowLayout {
                spacing: 8
                // Quieter while "everything as DSD" is on, which raises the rate itself (and can still be set).
                opacity: playback.toDsd === 0 ? 1 : 0.45
                TextButton { text: qsTr("Off"); lit: !playback.upsampling; onClicked: playback.setUpsampling(false) }
                TextButton { text: qsTr("To the output's highest rate"); lit: playback.upsampling; onClicked: playback.setUpsampling(true) }
            }
            Label2 {
                Layout.fillWidth: true
                Layout.maximumWidth: 860
                wrapMode: Text.Wrap
                text: playback.toDsd !== 0
                      ? qsTr("Not in use now: \"everything as DSD\" is on (below), and making DSD%1 raises the rate by itself, far beyond any PCM rate, through the filter chosen here. Upsampling is used only where PCM has to be played after all: while the volume is turned down, or to an output that takes no DSD.").arg(playback.toDsd)
                      : (playback.upsampling ? qsTr("PCM goes out at the highest rate this output has that is 2, 4, 8 or 16 times the file's own, so that the work a DAC otherwise does in its chip is done here, with a longer filter. DSD is left alone.")
                         : qsTr("Off: PCM goes out at the file's own rate, untouched."))
            }
            Label2 {
                Layout.topMargin: 6
                text: qsTr("The filter for it")
            }
            Flow {
                Layout.fillWidth: true
                spacing: 8
                Repeater {
                    model: [{ word: qsTr("Sharp"), filter: 0 }, { word: qsTr("Sharp, ringing behind"), filter: 1 }, { word: qsTr("Gentle"), filter: 2 }, { word: qsTr("Gentle, ringing behind"), filter: 3 }]
                    TextButton {
                        required property var modelData
                        text: modelData.word
                        lit: playback.filter === modelData.filter
                        onClicked: playback.setFilter(modelData.filter)
                    }
                }
            }
            Label2 {
                Layout.fillWidth: true
                Layout.maximumWidth: 860
                wrapMode: Text.Wrap
                text: (playback.filter === 0 ? qsTr("Sharp: keeps everything up to 20 kHz (for 44.1 kHz audio) and nothing above 22. It rings for a few milliseconds at that edge, half before a sound and half behind it.")
                       : playback.filter === 1 ? qsTr("Sharp, ringing behind: the same in level, with all of its ringing behind a sound and none before it. The top of the band comes a little later than the rest.")
                       : playback.filter === 2 ? qsTr("Gentle: lets go from 16 kHz on (0.6 dB down at 20 kHz, for 44.1 kHz audio) and is a sixth as long, so it rings that much less. A faint copy of the music's top is left just above 22 kHz.")
                       : qsTr("Gentle, ringing behind: the gentle one with all of its ringing behind a sound."))
                      + qsTr(" It is used wherever Arietta changes the sample rate: here, when an output cannot run at a file's rate, and as the first step of \"everything as DSD\".")
            }

            // Everything as DSD: PCM is made into DSD on its way out, for a DAC one prefers to feed DSD.
            Label2 {
                Layout.topMargin: 18
                text: qsTr("Everything as DSD")
                caps: true
                color: Theme.signal
            }
            RowLayout {
                spacing: 8
                Repeater {
                    model: [{ word: qsTr("Off"), multiple: 0 }, { word: "DSD64", multiple: 64 }, { word: "DSD128", multiple: 128 }, { word: "DSD256", multiple: 256 }]
                    TextButton {
                        required property var modelData
                        text: modelData.word
                        lit: playback.toDsd === modelData.multiple
                        onClicked: playback.setToDsd(modelData.multiple)
                    }
                }
            }
            Label2 {
                Layout.fillWidth: true
                Layout.maximumWidth: 860
                wrapMode: Text.Wrap
                text: (playback.toDsd === 0 ? qsTr("Off: PCM goes out as PCM.")
                       : qsTr("PCM is made into DSD%1 on its way out, with Arietta's own modulator, as loud as it would be from a disc. DSD that nothing is done to still goes out as it is; DSD that the equaliser or crossfeed turned into PCM leaves as DSD again. Where the output takes no such DSD, and while the volume is turned down, PCM is played.").arg(playback.toDsd))
                      + qsTr(" For a DAC you prefer to feed DSD. It takes processor time, more so at the higher rates.")
            }
            // What it means for the track that plays: a file that is DSD already is left alone.
            Label2 {
                Layout.fillWidth: true
                Layout.maximumWidth: 860
                visible: text.length > 0
                wrapMode: Text.Wrap
                text: playback.toDsdNow
                color: Theme.paper
            }

            // An AirPlay receiver plays what it is sent so long after: how long a jump or a resume
            // takes to be heard. Kept with the output.
            Label2 {
                Layout.topMargin: 18
                visible: playback.outputKind === "airplay"
                text: qsTr("Delay on the receiver")
                caps: true
                color: Theme.signal
            }
            RowLayout {
                visible: playback.outputKind === "airplay"
                spacing: 8
                Repeater {
                    model: [0.25, 0.5, 1, 2]
                    TextButton {
                        required property var modelData
                        text: qsTr("%1 s").arg(modelData.toLocaleString(Qt.locale(), "f", modelData === 0.25 ? 2 : modelData < 1 ? 1 : 0))
                        lit: Math.abs(playback.airplayDelay - modelData) < 0.001
                        onClicked: playback.setAirplayDelay(modelData)
                    }
                }
            }
            Label2 {
                Layout.fillWidth: true
                Layout.maximumWidth: 860
                visible: playback.outputKind === "airplay"
                wrapMode: Text.Wrap
                text: qsTr("The receiver plays the music this long after it is sent, so a jump, a resume or the first track take this long to be heard. Shorter needs a network that delays and loses less: if the sound drops out, choose more. Where the receiver says it needs more, it gets more.")
            }

            // DSD over PCM: a word about the output's DAC, so kept with the output.
            Label2 {
                Layout.topMargin: 18
                text: qsTr("DSD over PCM")
                caps: true
                color: Theme.signal
            }
            RowLayout {
                spacing: 8
                TextButton { text: qsTr("Off"); lit: !playback.dop; onClicked: playback.setDop(false) }
                TextButton { text: qsTr("On"); lit: playback.dop; onClicked: playback.setDop(true) }
            }
            Label2 {
                Layout.fillWidth: true
                Layout.maximumWidth: 860
                wrapMode: Text.Wrap
                text: (playback.dop ? qsTr("On: where the output does not take DSD as DSD, it is sent inside PCM (DoP), and the DAC takes it out again.")
                                    : qsTr("Off: where the output does not take DSD as DSD, it is converted to PCM."))
                      + qsTr(" Only for a device whose maker says it takes DoP: one that does not plays it as faint noise or not at all. Most receivers take DSD over HDMI only from disc players, in a form a computer's HDMI output cannot send, and DoP not at all; if yours says it does, switch it on for that output.")
            }

            // DSD made into PCM: where the output takes no DSD, or something works on PCM.
            Label2 {
                Layout.topMargin: 18
                text: qsTr("DSD made into PCM")
                caps: true
                color: Theme.signal
            }
            RowLayout {
                spacing: 8
                Repeater {
                    model: [{ word: qsTr("Standard"), filter: 0 }, { word: qsTr("Steep"), filter: 1 }, { word: qsTr("Wide"), filter: 2 }]
                    TextButton {
                        required property var modelData
                        text: modelData.word
                        lit: playback.dsdFilter === modelData.filter
                        onClicked: playback.setDsdToPcm(modelData.filter, playback.dsdUp)
                    }
                }
            }
            Label2 {
                Layout.fillWidth: true
                Layout.maximumWidth: 860
                wrapMode: Text.Wrap
                text: (playback.dsdFilter === 1 ? qsTr("Steep: flat to 20 kHz, nothing above 24 kHz. Next to none of DSD's own noise, which rises above 20 kHz, reaches the PCM; the filter rings a little longer, and takes more processor time.")
                       : playback.dsdFilter === 2 ? qsTr("Wide: flat to 40 kHz, nothing above 80 kHz. More of what a recording holds above 22 kHz, and more of DSD's own noise with it: on DSD64 much of what is above 30 kHz is that noise.")
                       : qsTr("Standard: flat to 22 kHz, nothing above 60 kHz. Short and gentle; some of DSD's noise above 22 kHz comes through, far above hearing."))
                      + qsTr(" Used wherever DSD becomes PCM: an output that takes no DSD, the volume turned down, the equaliser and the like. DSD that goes out as DSD is not touched.")
            }
            Label2 { text: qsTr("Its level") }
            RowLayout {
                spacing: 8
                TextButton { text: qsTr("As on the disc"); lit: !playback.dsdUp; onClicked: playback.setDsdToPcm(playback.dsdFilter, false) }
                TextButton { text: qsTr("6 dB up"); lit: playback.dsdUp; onClicked: playback.setDsdToPcm(playback.dsdFilter, true) }
            }
            Label2 {
                Layout.fillWidth: true
                Layout.maximumWidth: 860
                wrapMode: Text.Wrap
                text: playback.dsdUp
                      ? qsTr("6 dB up: a disc's reference level becomes PCM's full scale, as loud as PCM masters usually are. Many discs go above that level, and what does is cut off at the device: Arietta counts such samples and says so. A track made equally loud is at the level that makes it so instead.")
                      : qsTr("As on the disc: a disc's reference level is 6 dB below PCM's full scale, so nothing can be cut off, and DSD sounds quieter than most PCM.")
            }

            // Dolby and DTS streams to a receiver that decodes them itself.
            Label2 {
                Layout.topMargin: 18
                text: qsTr("Atmos, DTS:X and other streams to a receiver")
                caps: true
                color: Theme.signal
            }
            RowLayout {
                spacing: 8
                TextButton { text: qsTr("Decoded here"); lit: !playback.streams; onClicked: playback.setStreams(false) }
                TextButton { text: qsTr("As the file has it"); lit: playback.streams; onClicked: playback.setStreams(true) }
            }
            Label2 {
                Layout.fillWidth: true
                Layout.maximumWidth: 860
                wrapMode: Text.Wrap
                text: (playback.streams ? qsTr("Dolby Atmos (in Dolby Digital Plus or Dolby TrueHD), DTS:X, and Dolby Digital, Dolby Digital Plus, Dolby TrueHD, DTS and DTS-HD without them, go to the receiver as the file has them, and it decodes them itself. Atmos and DTS:X are heard only this way: decoded here, a file gives its channels and nothing more. Only where the output says its receiver takes them: an HDMI output chosen directly. While the volume here is turned down, or the equaliser or another setting above works on the sound, they are decoded here.")
                                        : qsTr("They are decoded here, to their channels, and go out as PCM like any file: without the heights and objects of Atmos and DTS:X, which only a receiver's own decoder makes of them."))
            }
            Label2 {
                Layout.fillWidth: true
                Layout.maximumWidth: 860
                visible: text.length > 0
                wrapMode: Text.Wrap
                text: playback.streamsNow
                color: Theme.paper
            }
        }

        ColumnLayout {
            Layout.fillWidth: true
            spacing: 12
            visible: page.tab === "sound"
            // Everything equally loud: off unless asked for, and said in the path line when it does something.
            Label2 {
                Layout.topMargin: 18
                text: qsTr("Everything equally loud")
                caps: true
                color: Theme.signal
            }
            RowLayout {
                spacing: 8
                Repeater {
                    model: [{ word: qsTr("Off"), mode: 0 }, { word: qsTr("By tracks"), mode: 1 }, { word: qsTr("By albums"), mode: 2 }, { word: qsTr("Automatic"), mode: 3 }]
                    TextButton {
                        required property var modelData
                        text: modelData.word
                        lit: playback.levelMode === modelData.mode
                        onClicked: playback.setLevelMode(modelData.mode)
                    }
                }
                Item { Layout.preferredWidth: 12 }
                TextButton {
                    text: library.measuring ? qsTr("Stop measuring") : qsTr("Measure now")
                    enabledNow: !library.empty
                    onClicked: library.measuring ? library.stopMeasuring() : library.measureLoudness()
                }
            }
            // The way says what is measured and matched; "How loud" below says to what level.
            Label2 {
                Layout.fillWidth: true
                Layout.maximumWidth: 860
                wrapMode: Text.Wrap
                text: playback.levelMode === 0 ? qsTr("Off: every track plays at its own level, untouched.")
                      : (playback.levelMode === 1 ? qsTr("By tracks: every track is brought to the loudness chosen under “How loud”, each measured by itself.")
                         : playback.levelMode === 2 ? qsTr("By albums: every album is brought to the loudness chosen under “How loud”, measured as a whole, so that its tracks stay as they are against each other: a quiet song stays quieter than a loud one.")
                         : qsTr("Automatic: by albums where the track before or after in the queue is of the same album (an album that plays in order), by tracks otherwise (tracks shuffled, a playlist of many albums)."))
                        + " " + qsTr("Never turned up so far that it clips. DSD that goes out as DSD keeps its level. New music is measured by itself.")
            }
            // What it does to what plays now, where that is not plain (Playback::soundNow).
            Label2 {
                Layout.fillWidth: true
                Layout.maximumWidth: 860
                visible: text.length > 0
                wrapMode: Text.Wrap
                text: playback.soundNow.level || ""
                color: Theme.paper
            }
            Label2 {
                Layout.fillWidth: true
                Layout.maximumWidth: 860
                wrapMode: Text.Wrap
                visible: text.length > 0
                text: library.loudnessText
                color: library.measuring ? Theme.signal : Theme.dim
            }
            RowLayout {
                visible: playback.levelMode !== 0
                spacing: 8
                Label2 { text: qsTr("How loud"); Layout.rightMargin: 10 }
                Repeater {
                    model: [{ word: "-23 LUFS", lufs: -23 }, { word: "-18 LUFS", lufs: -18 }, { word: "-14 LUFS", lufs: -14 }]
                    TextButton {
                        required property var modelData
                        text: modelData.word
                        lit: playback.levelTarget === modelData.lufs
                        onClicked: playback.setLevelTarget(modelData.lufs)
                    }
                }
            }
            Label2 {
                visible: playback.levelMode !== 0
                Layout.fillWidth: true
                Layout.maximumWidth: 860
                wrapMode: Text.Wrap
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
                visible: (library.loudnessWrite.state || "") === ""
                Layout.fillWidth: true
                Layout.maximumWidth: 860
                wrapMode: Text.Wrap
                color: Theme.dim
                text: qsTr("For other players, so that they can play the music equally loud too: ReplayGain's tags (in Opus files their own), against -18 LUFS whatever is chosen above. Only what Arietta has measured; DSD files are left alone, since other players make PCM of them at levels of their own. Each file is written as a copy, checked to the last sample, and put in its place.")
            }
            Label2 {
                readonly property string state: library.loudnessWrite.state || ""
                readonly property var kept: library.loudnessWrite.kept || []
                visible: state.length > 0
                Layout.fillWidth: true
                Layout.maximumWidth: 860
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
            RowLayout {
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
                Layout.topMargin: 18
                text: qsTr("Pre-emphasis")
                caps: true
                color: Theme.signal
            }
            RowLayout {
                spacing: 8
                TextButton {
                    text: qsTr("Undone where the disc says so")
                    lit: playback.deemphasis
                    onClicked: playback.setDeemphasis(true)
                }
                TextButton {
                    text: qsTr("Left as it is")
                    lit: !playback.deemphasis
                    onClicked: playback.setDeemphasis(false)
                }
            }
            Label2 {
                Layout.fillWidth: true
                Layout.maximumWidth: 860
                wrapMode: Text.Wrap
                text: qsTr("Some CDs, mostly from the 1980s, were mastered with their treble raised, for the player to lower again as the CD standard says. A disc says so of such a track, and so does the cue sheet of its rip (\u201cFLAGS PRE\u201d). Undone, they sound as they were meant to; left as they are, they have up to 10 dB too much treble. Other music is never touched.")
            }

            // The voice made quieter, for singing along (voice.h); also on the karaoke page.
            Label2 {
                Layout.topMargin: 18
                text: qsTr("Voice quieter")
                caps: true
                color: Theme.signal
            }
            RowLayout {
                spacing: 8
                TextButton {
                    text: qsTr("For singing along")
                    name: qsTr("Voice quieter, for singing along")
                    lit: playback.voiceQuieter
                    onClicked: playback.setVoiceQuieter(true)
                }
                TextButton {
                    text: qsTr("Off")
                    name: qsTr("Voice as recorded")
                    lit: !playback.voiceQuieter
                    onClicked: playback.setVoiceQuieter(false)
                }
            }
            Label2 {
                Layout.fillWidth: true
                Layout.maximumWidth: 860
                wrapMode: Text.Wrap
                text: qsTr("Frequency by frequency, what is the same in both channels is taken out between 150 Hz and 8 kHz, where a singer mostly is. The bass, the cymbals and whatever is placed to one side stay as they were. A voice recorded in stereo or with much echo stays in part, and anything else in the middle goes with the voice. Only for music in two channels, left and right.")
            }
            Label2 {
                Layout.fillWidth: true
                Layout.maximumWidth: 860
                visible: text.length > 0
                wrapMode: Text.Wrap
                text: playback.soundNow.voice || ""
                color: Theme.paper
            }

            // The end of a track laid over the beginning of the next (crossfade.h); off unless asked for.
            Label2 {
                Layout.topMargin: 18
                text: qsTr("Crossfade")
                caps: true
                color: Theme.signal
            }
            RowLayout {
                spacing: 8
                Repeater {
                    model: [{ word: qsTr("Off"), seconds: 0 }, { word: qsTr("2 s"), seconds: 2 }, { word: qsTr("4 s"), seconds: 4 },
                            { word: qsTr("6 s"), seconds: 6 }, { word: qsTr("10 s"), seconds: 10 }]
                    TextButton {
                        required property var modelData
                        text: modelData.word
                        name: modelData.seconds > 0 ? qsTr("Crossfade of %1 seconds").arg(modelData.seconds) : qsTr("No crossfade")
                        lit: Math.abs(playback.crossfade - modelData.seconds) < 0.05
                        onClicked: playback.setCrossfade(modelData.seconds, playback.crossfadeWithinAlbums)
                    }
                }
            }
            RowLayout {
                spacing: 8
                visible: playback.crossfade > 0
                TextButton {
                    text: qsTr("Not within an album")
                    lit: !playback.crossfadeWithinAlbums
                    onClicked: playback.setCrossfade(playback.crossfade, false)
                }
                TextButton {
                    text: qsTr("Also within an album")
                    lit: playback.crossfadeWithinAlbums
                    onClicked: playback.setCrossfade(playback.crossfade, true)
                }
            }
            Label2 {
                Layout.fillWidth: true
                Layout.maximumWidth: 860
                wrapMode: Text.Wrap
                text: qsTr("The end of a track fades out as the next one fades in over it, where the next one comes by itself (not after a click or a jump) and is played in the same way. Not for a disc in the drive, radio or talk, nor for DSD that goes out as DSD or a stream for a receiver. Between the tracks of one album it is left out unless asked for: many albums run from one track into the next. While a fade is heard, the path says so and the music is not bit-perfect; everywhere else it is as it was.")
            }
            // What it does to what plays now, where that is not plain (Playback::soundNow).
            Label2 {
                Layout.fillWidth: true
                Layout.maximumWidth: 860
                visible: text.length > 0
                wrapMode: Text.Wrap
                text: playback.soundNow.crossfade || ""
                color: Theme.paper
            }

            // Where bits are taken away (the volume turned down, a device of fewer bits), the
            // dither's hiss is shaped (dither.h).
            Label2 {
                Layout.topMargin: 18
                text: qsTr("Noise shaping")
                caps: true
                color: Theme.signal
            }
            RowLayout {
                spacing: 8
                TextButton {
                    text: qsTr("Hiss where the ear hears least")
                    lit: page.noiseShaping
                    onClicked: page.setNoiseShaping(true)
                }
                TextButton {
                    text: qsTr("Even hiss")
                    lit: !page.noiseShaping
                    onClicked: page.setNoiseShaping(false)
                }
            }
            Label2 {
                Layout.fillWidth: true
                Layout.maximumWidth: 860
                wrapMode: Text.Wrap
                text: qsTr("Where Arietta takes bits away (the volume turned down, a device that takes 16 bits), it adds a faint hiss so that nothing quieter than the last bit is lost. At 16 bits and fewer, at 44.1 and 48 kHz, that hiss can be moved from the middle of the range, where the ear hears best, to the very top, where it hears least: up to 24 dB less where it matters, more above 15 kHz. Music played as it is, at full volume, is never touched.")
            }
            // What it does to what plays now, where that is not plain (Playback::soundNow).
            Label2 {
                Layout.fillWidth: true
                Layout.maximumWidth: 860
                visible: text.length > 0
                wrapMode: Text.Wrap
                text: playback.soundNow.noiseShaping || ""
                color: Theme.paper
            }

            // Another speed with the pitch kept (an audiobook faster), another pitch at the same
            // speed (a piece in another key to play along with).
            Label2 {
                Layout.topMargin: 18
                text: qsTr("Speed and pitch")
                caps: true
                color: Theme.signal
            }
            Flow {
                Layout.fillWidth: true
                Layout.maximumWidth: 860
                spacing: 8
                visible: playback.speedPossible
                Repeater {
                    model: [0.75, 1, 1.25, 1.5, 1.75, 2]
                    TextButton {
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
            RowLayout {
                spacing: 8
                visible: playback.speedPossible
                TextButton {
                    text: qsTr("A semitone lower")
                    enabledNow: playback.pitch > -12
                    onClicked: playback.setPitch(playback.pitch - 1)
                }
                TextButton {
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
                Layout.maximumWidth: 860
                wrapMode: Text.Wrap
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
                Layout.maximumWidth: 860
                wrapMode: Text.Wrap
                color: Theme.paper
                text: playback.talkWords
            }
            Label2 {
                Layout.fillWidth: true
                Layout.maximumWidth: 860
                wrapMode: Text.Wrap
                text: playback.speedPossible
                      ? qsTr("Faster, a voice stays a voice and a chord a chord: what changes the speed keeps the pitch, and the other way round (Rubber Band does it). Meant for audiobooks, talks and practice; nothing so played is bit-perfect, DSD is made into PCM for it, and Dolby and DTS are decoded here instead of going to a receiver. Stations are heard as they come. Audiobooks and podcasts (an .m4b file, or a genre that says so) have a speed of their own. [ and ] change the speed of what plays, = goes back to as recorded and again to what was set.")
                      : qsTr("This build of Arietta has no Rubber Band, the library that changes speed and pitch.")
            }
            // What it does to what plays now, where that is not plain (Playback::soundNow).
            Label2 {
                Layout.fillWidth: true
                Layout.maximumWidth: 860
                visible: text.length > 0
                wrapMode: Text.Wrap
                text: playback.soundNow.speed || ""
                color: Theme.paper
            }

            Label2 {
                Layout.fillWidth: true
                Layout.maximumWidth: 860
                Layout.topMargin: 14
                wrapMode: Text.Wrap
                color: Theme.paper
                text: qsTr("The settings that follow belong to the output in use. Another output has its own: what suits headphones stays with the headphones.")
            }

            // The equaliser: a correction curve for headphones or loudspeakers, from a file.
            Label2 {
                Layout.topMargin: 18
                text: qsTr("Equaliser")
                caps: true
                color: Theme.signal
            }
            Flow {
                Layout.fillWidth: true
                spacing: 8
                TextButton { text: qsTr("Off"); lit: playback.eqName.length === 0; onClicked: playback.chooseEq("") }
                Repeater {
                    model: playback.eqProfiles
                    TextButton {
                        required property string modelData
                        text: modelData
                        lit: playback.eqName === modelData
                        onClicked: playback.chooseEq(modelData)
                    }
                }
                TextButton { text: qsTr("Load a profile"); onClicked: eqChooser.open() }
                TextButton {
                    text: qsTr("Make a new one")
                    onClicked: {
                        let name = qsTr("My profile")
                        for (let i = 2; playback.eqProfiles.indexOf(name) >= 0; ++i) name = qsTr("My profile %1").arg(i)
                        if (playback.newEq(name)) ApplicationWindow.window.openEq()
                    }
                }
                TextButton { visible: playback.eqName.length > 0; text: qsTr("Change it"); strong: true; onClicked: ApplicationWindow.window.openEq() }
                TextButton { visible: playback.eqName.length > 0; text: qsTr("Forget this one"); onClicked: playback.removeEq(playback.eqName) }
                Field {
                    visible: playback.eqName.length > 0
                    width: 200
                    hint: qsTr("Another name for it")
                    onAccepted: {
                        if (text.trim().length > 0) playback.renameEq(playback.eqName, text)
                        text = ""
                    }
                }
            }
            Label2 {
                Layout.fillWidth: true
                Layout.maximumWidth: 860
                wrapMode: Text.Wrap
                text: (playback.eqName.length === 0 ? qsTr("Off: nothing is filtered.")
                       : qsTr("Everything that plays goes through \"%1\", a little lower where the profile raises something, so that it cannot clip. DSD is converted to PCM for it.").arg(playback.eqName))
                      + qsTr(" A profile is a text file as Equalizer APO and the AutoEq project write them (for headphones: the file called ParametricEQ.txt).")
            }

            // Crossfeed: for headphones, gives each ear some of the other channel, as loudspeakers do.
            Label2 {
                Layout.topMargin: 18
                text: qsTr("Crossfeed for headphones")
                caps: true
                color: Theme.signal
            }
            RowLayout {
                spacing: 8
                Repeater {
                    model: [{ word: qsTr("Off"), strength: 0 }, { word: qsTr("Light"), strength: 1 }, { word: qsTr("Medium"), strength: 2 }, { word: qsTr("Strong"), strength: 3 }]
                    TextButton {
                        required property var modelData
                        text: modelData.word
                        lit: playback.crossfeed === modelData.strength
                        onClicked: playback.setCrossfeed(modelData.strength)
                    }
                }
            }
            Label2 {
                Layout.fillWidth: true
                Layout.maximumWidth: 860
                wrapMode: Text.Wrap
                text: (playback.crossfeed === 0 ? qsTr("Off: each ear hears its own channel only.")
                       : qsTr("Each ear also hears the low notes of the other channel, a little softer and a third of a millisecond later, as it would from loudspeakers. What is in the middle is not changed. DSD is converted to PCM for it."))
                      + qsTr(" For recordings that tire on headphones because an instrument sits on one side only. Not for loudspeakers.")
            }

            // Mixing down: where the output has fewer loudspeakers than the music has channels.
            Label2 {
                Layout.topMargin: 18
                text: qsTr("Mixing down")
                caps: true
                color: Theme.signal
            }
            GridLayout {
                columns: 2
                columnSpacing: 18
                rowSpacing: 8
                Label2 { text: qsTr("The centre") }
                RowLayout {
                    spacing: 8
                    Repeater {
                        model: [{ word: "-3 dB", db: -3 }, { word: "-4.5 dB", db: -4.5 }, { word: "-6 dB", db: -6 }]
                        TextButton {
                            required property var modelData
                            text: modelData.word
                            lit: playback.mixCentre === modelData.db
                            onClicked: playback.setMixLevels(modelData.db, playback.mixSurrounds, playback.mixLfe)
                        }
                    }
                }
                Label2 { text: qsTr("The surrounds") }
                RowLayout {
                    spacing: 8
                    Repeater {
                        model: [{ word: "-3 dB", db: -3 }, { word: "-6 dB", db: -6 }, { word: qsTr("Left out"), db: -100 }]
                        TextButton {
                            required property var modelData
                            text: modelData.word
                            lit: playback.mixSurrounds === modelData.db
                            onClicked: playback.setMixLevels(playback.mixCentre, modelData.db, playback.mixLfe)
                        }
                    }
                }
                Label2 { text: qsTr("The bass channel") }
                RowLayout {
                    spacing: 8
                    TextButton { text: qsTr("Left out"); lit: !playback.mixLfe; onClicked: playback.setMixLevels(playback.mixCentre, playback.mixSurrounds, false) }
                    TextButton { text: qsTr("Mixed in"); lit: playback.mixLfe; onClicked: playback.setMixLevels(playback.mixCentre, playback.mixSurrounds, true) }
                }
            }
            Label2 {
                Layout.fillWidth: true
                Layout.maximumWidth: 860
                wrapMode: Text.Wrap
                text: qsTr("Where this output has fewer loudspeakers than the music has channels (5.1 to stereo headphones or a stereo DAC), Arietta mixes them down itself: the centre to left and right, a surround to the front on its side, at these levels. ")
                      + qsTr("The bass channel is left out as the standards advise (it is meant for a subwoofer, 10 dB up); mixed in, it goes to the front loudspeakers at -3 dB each. The whole mix is lowered so far that it cannot clip, and the path line says what was done.")
            }

            // A correction filter: what a measuring program worked out for a room, as impulse responses.
            Label2 {
                Layout.topMargin: 18
                text: qsTr("Correction filter")
                caps: true
                color: Theme.signal
            }
            Flow {
                Layout.fillWidth: true
                spacing: 8
                TextButton { text: qsTr("Off"); lit: playback.correctionName.length === 0; onClicked: playback.chooseCorrection("") }
                Repeater {
                    model: playback.corrections
                    TextButton {
                        required property string modelData
                        text: modelData
                        lit: playback.correctionName === modelData
                        onClicked: playback.chooseCorrection(modelData)
                    }
                }
                TextButton { text: qsTr("Load a filter"); onClicked: correctionChooser.open() }
                TextButton { visible: playback.correctionName.length > 0; text: qsTr("Forget this one"); onClicked: playback.removeCorrection(playback.correctionName) }
                Field {
                    visible: playback.correctionName.length > 0
                    width: 200
                    hint: qsTr("Another name for it")
                    onAccepted: {
                        if (text.trim().length > 0) playback.renameCorrection(playback.correctionName, text)
                        text = ""
                    }
                }
            }
            Label2 {
                Layout.fillWidth: true
                Layout.maximumWidth: 860
                wrapMode: Text.Wrap
                text: (playback.correctionName.length === 0 ? qsTr("Off: nothing is filtered.")
                       : qsTr("Everything that plays goes through \"%1\", lower by as much as the filter raises anything. DSD is converted to PCM for it.").arg(playback.correctionName))
                      + qsTr(" A filter is what a program that measures a room and its loudspeakers writes: impulse responses as audio files (WAV). Choose one file, or all that belong together: one per channel (named left and right, or L and R), and the same again for other sample rates.")
            }
        }


    }
    }
}
