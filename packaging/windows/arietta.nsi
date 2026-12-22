; SPDX-FileCopyrightText: 2026 Arietta contributors
; SPDX-License-Identifier: GPL-3.0-or-later
;
; The installer of Arietta for Windows (NSIS 3), made by tools/windows_installer.py from a folder
; that tools/windows_package.py made. It installs for the user who runs it (no administrator, no
; question from Windows): the programs into %LOCALAPPDATA%\Programs\Arietta, an entry in the Start
; menu, Arietta among the programs "Open with" offers for every kind of file it plays (it never
; makes itself the default: Windows leaves that to the listener), "Play with Arietta" and "Add to
; Arietta's queue" on those files and on folders, and an entry under Settings, Apps, which
; uninstalls it. The library and the settings (%LOCALAPPDATA%\Arietta) are not the installer's:
; an uninstall leaves them unless asked, and music is never touched.
;
; Given by the script: VERSION (0.2.0), SOURCE (the folder), OUT (the installer to make), ICON,
; SIZE_KB, and the files files.nsh, unfiles.nsh and kinds.nsh beside this one.

Unicode true
SetCompressor /SOLID lzma
RequestExecutionLevel user
ManifestDPIAware true

!include "MUI2.nsh"
!include "LogicLib.nsh"
!include "Sections.nsh"

!define APP "Arietta"
!define UNINSTALL "Software\Microsoft\Windows\CurrentVersion\Uninstall\Arietta"
!define APP_PATHS "Software\Microsoft\Windows\CurrentVersion\App Paths\arietta.exe"
!define CLASSES "Software\Classes"
!define CAPABILITIES "Software\Arietta\Capabilities"

Name "${APP}"
OutFile "${OUT}"
InstallDir "$LOCALAPPDATA\Programs\Arietta"
InstallDirRegKey HKCU "${UNINSTALL}" "InstallLocation"
BrandingText "Arietta ${VERSION}"

VIProductVersion "${VERSION}.0"
VIFileVersion "${VERSION}.0"
VIAddVersionKey /LANG=0 "ProductName" "Arietta"
VIAddVersionKey /LANG=0 "FileDescription" "Arietta setup"
VIAddVersionKey /LANG=0 "FileVersion" "${VERSION}"
VIAddVersionKey /LANG=0 "ProductVersion" "${VERSION}"
VIAddVersionKey /LANG=0 "CompanyName" "Arietta contributors"
VIAddVersionKey /LANG=0 "LegalCopyright" "GPL-3.0-or-later"

!define MUI_ICON "${ICON}"
!define MUI_UNICON "${ICON}"
!define MUI_ABORTWARNING
!define MUI_COMPONENTSPAGE_NODESC
!define MUI_FINISHPAGE_RUN "$INSTDIR\arietta.exe"
!define MUI_FINISHPAGE_RUN_TEXT "$(StartNow)"

!insertmacro MUI_PAGE_DIRECTORY
!insertmacro MUI_PAGE_COMPONENTS
!insertmacro MUI_PAGE_INSTFILES
!insertmacro MUI_PAGE_FINISH
!insertmacro MUI_UNPAGE_CONFIRM
!insertmacro MUI_UNPAGE_COMPONENTS
!insertmacro MUI_UNPAGE_INSTFILES

!insertmacro MUI_LANGUAGE "English"
!insertmacro MUI_LANGUAGE "German"
!insertmacro MUI_LANGUAGE "Croatian"

LangString Programs ${LANG_ENGLISH} "Arietta"
LangString Programs ${LANG_GERMAN} "Arietta"
LangString Programs ${LANG_CROATIAN} "Arietta"
LangString OnDesktop ${LANG_ENGLISH} "A shortcut on the desktop"
LangString OnDesktop ${LANG_GERMAN} "Eine Verknüpfung auf dem Desktop"
LangString OnDesktop ${LANG_CROATIAN} "Prečac na radnoj površini"
LangString Play ${LANG_ENGLISH} "Play with Arietta"
LangString Play ${LANG_GERMAN} "Mit Arietta abspielen"
LangString Play ${LANG_CROATIAN} "Reproduciraj u Arietti"
LangString Queue ${LANG_ENGLISH} "Add to Arietta's queue"
LangString Queue ${LANG_GERMAN} "Zu Ariettas Warteschlange hinzufügen"
LangString Queue ${LANG_CROATIAN} "Dodaj u Ariettin red"
LangString StartNow ${LANG_ENGLISH} "Start Arietta"
LangString StartNow ${LANG_GERMAN} "Arietta starten"
LangString StartNow ${LANG_CROATIAN} "Pokreni Ariettu"
LangString Running ${LANG_ENGLISH} "Arietta is running. It will be closed for this (what it plays stops), and the queue is kept."
LangString Running ${LANG_GERMAN} "Arietta läuft. Es wird dafür beendet (die Wiedergabe hält an); die Warteschlange bleibt erhalten."
LangString Running ${LANG_CROATIAN} "Arietta je pokrenuta. Zatvorit će se zbog ovoga (reprodukcija staje), a red za reprodukciju ostaje sačuvan."
LangString Library ${LANG_ENGLISH} "Also remove the library, the settings and the queue (your music stays)"
LangString Library ${LANG_GERMAN} "Auch die Bibliothek, die Einstellungen und die Warteschlange entfernen (Ihre Musik bleibt)"
LangString Library ${LANG_CROATIAN} "Ukloni i zbirku, postavke i red za reprodukciju (vaša glazba ostaje)"
LangString Description ${LANG_ENGLISH} "A music player: bit-perfect PCM and DSD, a library, and CDs ripped exactly."
LangString Description ${LANG_GERMAN} "Ein Musikspieler: bitgenaues PCM und DSD, eine Bibliothek, und CDs genau gerippt."
LangString Description ${LANG_CROATIAN} "Glazbeni reproduktor: bit-perfect PCM i DSD, zbirka i točno ripani CD-ovi."

; Arietta in the Open with list of a kind of file (EXT, without its dot; NAME, what it is called),
; and the two entries of its menu.
!macro Kind EXT NAME
	${If} $LANGUAGE == ${LANG_GERMAN}
		WriteRegStr HKCU "${CLASSES}\Arietta.${EXT}" "" "${NAME}-Datei"
	${ElseIf} $LANGUAGE == ${LANG_CROATIAN}
		WriteRegStr HKCU "${CLASSES}\Arietta.${EXT}" "" "Datoteka ${NAME}"
	${Else}
		WriteRegStr HKCU "${CLASSES}\Arietta.${EXT}" "" "${NAME} file"
	${EndIf}
	WriteRegStr HKCU "${CLASSES}\Arietta.${EXT}\DefaultIcon" "" "$INSTDIR\arietta.exe,0"
	!insertmacro Verb "${CLASSES}\Arietta.${EXT}\shell\open" "$(Play)" ""
	WriteRegStr HKCU "${CLASSES}\.${EXT}\OpenWithProgids" "Arietta.${EXT}" ""
	WriteRegStr HKCU "${CLASSES}\Applications\arietta.exe\SupportedTypes" ".${EXT}" ""
	WriteRegStr HKCU "${CAPABILITIES}\FileAssociations" ".${EXT}" "Arietta.${EXT}"
	!insertmacro Verb "${CLASSES}\SystemFileAssociations\.${EXT}\shell\Arietta.Play" "$(Play)" ""
	!insertmacro Verb "${CLASSES}\SystemFileAssociations\.${EXT}\shell\Arietta.Queue" "$(Queue)" "--queue "
!macroend
!macro UnKind EXT NAME
	DeleteRegKey HKCU "${CLASSES}\Arietta.${EXT}"
	; Only Arietta's own value: the kind's key is everybody's.
	DeleteRegValue HKCU "${CLASSES}\.${EXT}\OpenWithProgids" "Arietta.${EXT}"
	DeleteRegKey HKCU "${CLASSES}\SystemFileAssociations\.${EXT}\shell\Arietta.Play"
	DeleteRegKey HKCU "${CLASSES}\SystemFileAssociations\.${EXT}\shell\Arietta.Queue"
!macroend
; An entry of a menu. Explorer starts the program once for each file chosen, so each start says
; that it is one of several (--together: the Arietta that runs takes them as one, in name order).
!macro Verb KEY TEXT HOW
	WriteRegStr HKCU "${KEY}" "" "${TEXT}"
	WriteRegStr HKCU "${KEY}" "Icon" "$INSTDIR\arietta.exe,0"
	WriteRegStr HKCU "${KEY}" "MultiSelectModel" "Player"
	WriteRegStr HKCU "${KEY}\command" "" '"$INSTDIR\arietta.exe" ${HOW}--together "%1"'
!macroend

; Arietta that runs from this folder is asked to quit (its queue and place are kept, as when its
; window is closed), so that its files can be replaced or removed.
!macro QuitArietta
	${If} ${FileExists} "$INSTDIR\arietta.exe"
		ExecWait '"$INSTDIR\arietta.exe" --what' $0
		${If} $0 == 0
			${IfNot} ${Silent}
				MessageBox MB_OKCANCEL|MB_ICONINFORMATION "$(Running)" /SD IDOK IDOK +2
				Abort
			${EndIf}
			ExecWait '"$INSTDIR\arietta.exe" --quit'
			Sleep 2000
		${EndIf}
	${EndIf}
!macroend

Section "$(Programs)" Programs
	SectionIn RO
	!insertmacro QuitArietta
	; An installation from before is taken away by its own uninstaller first, so that nothing of
	; it is left beside the new one (the library and the settings are not part of it).
	ReadRegStr $1 HKCU "${UNINSTALL}" "InstallLocation"
	${If} $1 != ""
	${AndIf} ${FileExists} "$1\uninstall.exe"
		ExecWait '"$1\uninstall.exe" /S _?=$1'
		Delete "$1\uninstall.exe"
		RMDir "$1"
	${EndIf}
	!include "files.nsh"
	SetOutPath "$INSTDIR"
	WriteUninstaller "$INSTDIR\uninstall.exe"
	CreateShortCut "$SMPROGRAMS\Arietta.lnk" "$INSTDIR\arietta.exe" "" "$INSTDIR\arietta.exe" 0
	; "arietta" in the Run box and at the command prompt.
	WriteRegStr HKCU "${APP_PATHS}" "" "$INSTDIR\arietta.exe"
	WriteRegStr HKCU "${APP_PATHS}" "Path" "$INSTDIR"
	; Open with, the menus of files and folders, Settings' default programs.
	WriteRegStr HKCU "${CLASSES}\Applications\arietta.exe" "FriendlyAppName" "Arietta"
	WriteRegStr HKCU "${CLASSES}\Applications\arietta.exe\DefaultIcon" "" "$INSTDIR\arietta.exe,0"
	!insertmacro Verb "${CLASSES}\Applications\arietta.exe\shell\open" "$(Play)" ""
	WriteRegStr HKCU "${CAPABILITIES}" "ApplicationName" "Arietta"
	WriteRegStr HKCU "${CAPABILITIES}" "ApplicationDescription" "$(Description)"
	WriteRegStr HKCU "${CAPABILITIES}" "ApplicationIcon" "$INSTDIR\arietta.exe,0"
	WriteRegStr HKCU "Software\RegisteredApplications" "Arietta" "${CAPABILITIES}"
	!define KIND Kind
	!include "kinds.nsh"
	!undef KIND
	!insertmacro Verb "${CLASSES}\Directory\shell\Arietta.Play" "$(Play)" ""
	!insertmacro Verb "${CLASSES}\Directory\shell\Arietta.Queue" "$(Queue)" "--queue "
	; Settings, Apps.
	WriteRegStr HKCU "${UNINSTALL}" "DisplayName" "Arietta"
	WriteRegStr HKCU "${UNINSTALL}" "DisplayVersion" "${VERSION}"
	WriteRegStr HKCU "${UNINSTALL}" "Publisher" "Arietta contributors"
	WriteRegStr HKCU "${UNINSTALL}" "DisplayIcon" "$INSTDIR\arietta.exe,0"
	WriteRegStr HKCU "${UNINSTALL}" "InstallLocation" "$INSTDIR"
	WriteRegStr HKCU "${UNINSTALL}" "UninstallString" '"$INSTDIR\uninstall.exe"'
	WriteRegStr HKCU "${UNINSTALL}" "QuietUninstallString" '"$INSTDIR\uninstall.exe" /S'
	WriteRegStr HKCU "${UNINSTALL}" "URLInfoAbout" "https://github.com/ariettaplayer/arietta"
	WriteRegDWORD HKCU "${UNINSTALL}" "EstimatedSize" ${SIZE_KB}
	WriteRegDWORD HKCU "${UNINSTALL}" "NoModify" 1
	WriteRegDWORD HKCU "${UNINSTALL}" "NoRepair" 1
	; Explorer reads the kinds of files anew.
	System::Call 'shell32::SHChangeNotify(i 0x08000000, i 0, p 0, p 0)'
SectionEnd

Section /o "$(OnDesktop)" OnDesktop
	CreateShortCut "$DESKTOP\Arietta.lnk" "$INSTDIR\arietta.exe" "" "$INSTDIR\arietta.exe" 0
SectionEnd

; An update keeps a shortcut on the desktop that is there: the uninstaller of the installation
; before takes it away, so it is offered ticked where it is there now.
Function .onInit
	${If} ${FileExists} "$DESKTOP\Arietta.lnk"
		!insertmacro SelectSection ${OnDesktop}
	${EndIf}
FunctionEnd

Section "un.$(Programs)" UnPrograms
	SectionIn RO
	!insertmacro QuitArietta
	!include "unfiles.nsh"
	Delete "$INSTDIR\uninstall.exe"
	RMDir "$INSTDIR"
	Delete "$SMPROGRAMS\Arietta.lnk"
	Delete "$DESKTOP\Arietta.lnk"
	DeleteRegKey HKCU "${APP_PATHS}"
	DeleteRegKey HKCU "${CLASSES}\Applications\arietta.exe"
	DeleteRegValue HKCU "Software\RegisteredApplications" "Arietta"
	DeleteRegKey HKCU "Software\Arietta"
	!define KIND UnKind
	!include "kinds.nsh"
	!undef KIND
	DeleteRegKey HKCU "${CLASSES}\Directory\shell\Arietta.Play"
	DeleteRegKey HKCU "${CLASSES}\Directory\shell\Arietta.Queue"
	DeleteRegKey HKCU "${UNINSTALL}"
	System::Call 'shell32::SHChangeNotify(i 0x08000000, i 0, p 0, p 0)'
SectionEnd

; Never in a silent uninstall (an update runs the uninstaller of the installation before it).
Section /o "un.$(Library)" UnLibrary
	RMDir /r "$LOCALAPPDATA\Arietta"
SectionEnd
