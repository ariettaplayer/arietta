// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Arietta's manners on the desktop, as far as the listener decides them: a note when a track
// begins (notes.h), an icon among the desktop's small ones (the "tray"), and whether closing
// the window ends the program. All three are off until switched on, and kept between starts.
//
// The icon: a click shows the window or, if it is in front, puts it away; the middle button
// is play and pause; its menu has play, next, previous and "quit". It is what the desktop
// makes of Qt's own tray icon (on Linux a "status notifier item" on the session bus); where
// the desktop has no place for such icons, the switch for it says so.
//
// A window that was closed while the program stays is brought back by the icon, by the
// desktop's media widget, or by starting Arietta again (instance.h).
//
// Arietta has two windows, of which one is shown at a time: the full window (Main.qml) and the
// mini player (MiniPlayer.qml), a small one with what plays and its keys. Whichever stands for
// Arietta (`mini`) is what the icon, the media widget and a second start bring to the front, and
// what a start opens (the setting "mini"). Each keeps its own size and place ("window",
// "miniWindow"). The mini player can be kept above other windows where the system lets a
// program say so (`abovePossible`: X11, Windows, macOS; on Wayland only the desktop decides it).
//
// Both windows' frames (the title bar, the edge) take the colours of Arietta's look where the
// system lets a program say them (frame_colours.h).
#include <QColor>
#include <QObject>
#include <QPointer>
#include <QRect>
#include <QString>
#include <QTimer>
#include <QVariantMap>
#include <QWindow>

#include <functional>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include "app/frame_colours.h"

class Playback;
class QAction;
class QMenu;
class QQuickWindow;
class QSystemTrayIcon;
class TrackNotes;

class Desktop : public QObject {
	Q_OBJECT
	Q_PROPERTY(bool notes READ notes WRITE setNotes NOTIFY changed)
	Q_PROPERTY(bool notesPossible READ notesPossible CONSTANT)
	Q_PROPERTY(bool tray READ tray WRITE setTray NOTIFY changed)
	Q_PROPERTY(bool trayPossible READ trayPossible NOTIFY changed)
	Q_PROPERTY(bool keepRunning READ keepRunning WRITE setKeepRunning NOTIFY changed)
	Q_PROPERTY(bool mini READ mini WRITE setMini NOTIFY changed)
	Q_PROPERTY(bool miniAbove READ miniAbove WRITE setMiniAbove NOTIFY changed)
	Q_PROPERTY(bool abovePossible READ abovePossible CONSTANT)

public:
	// `live`: the app runs for a listener (not for a picture taken in passing, which must
	// leave no trace on anybody's desktop): only then is there an icon or a note.
	Desktop(Playback* playback, bool live, QObject* parent = nullptr);
	~Desktop() override;

	bool notes() const;
	void setNotes(bool on);
	bool notesPossible() const { return notes_ != nullptr; }
	bool tray() const;
	void setTray(bool on);
	bool trayPossible() const;
	bool keepRunning() const;
	void setKeepRunning(bool on);

	// Whether the mini player stands for Arietta. Set: the one window is shown in the other's
	// place, and that is kept for the next start.
	bool mini() const { return mini_on_; }
	void setMini(bool on);
	bool miniAbove() const;
	void setMiniAbove(bool on);
	bool abovePossible() const;

	// Before it is shown: its size then is its normal one, and so is its place if `placed`;
	// `maximized`: it is to be shown so (as it was left).
	void setWindow(QQuickWindow* window, bool placed = false, bool maximized = false);
	void setMiniWindow(QQuickWindow* window, bool placed = false);
	// The window's place, size and whether it is maximized, to be kept between starts
	// (window_place.h): as it was last seen neither minimized nor hidden. The same of the mini player.
	QVariantMap windowKept() const;
	QVariantMap miniKept() const;
	// Shows the window that stands for Arietta for the first time: the one shown when Arietta was
	// left (the setting "mini"), or as `mini` says (a picture of one or the other).
	void start(std::optional<bool> mini = std::nullopt);
	// The window that stands for Arietta now (shown or not).
	QQuickWindow* shownWindow() const;
	// Brings the window that stands for Arietta to the front, as it was before it was minimized or
	// hidden (maximized if it was: Qt's showNormal() would bring it back at its normal size). `token`:
	// what the desktop gave whoever asks as proof that the listener just did something (see
	// instance.h); empty: none.
	Q_INVOKABLE void showWindow(const QString& token = {});
	// Ends the program and begins it afresh (main.cpp), for what only a start can change: the
	// text size. The queue and the place are kept as at any end.
	Q_INVOKABLE void startAgain();
	// For tests: whether there is a tray is asked of `question`, and again after so long.
	void askForTray(std::function<bool()> question, int look_every_ms);
	const QMenu* trayMenu() const { return menu_.get(); }
	bool startsAgain() const { return again_; }

	// The colours of the look in use for the windows' frames (Main.qml, whenever the look
	// changes): `ground` the title bar, `text` its words, `quiet` its words while the window is
	// not in front, `edge` the window's edge; `light` a light look, `system` the system's look.
	// Kept, given to the program and to each window as it is made; nothing in a picture (`live`).
	Q_INVOKABLE void setFrameColours(const QColor& ground, const QColor& text, const QColor& quiet, const QColor& edge, bool light, bool system);
	const FrameColours& frameColours() const { return frame_; }

protected:
	bool eventFilter(QObject* watched, QEvent* event) override;

signals:
	void changed();

private:
	void applyTray();
	std::function<bool()> tray_question_;
	QTimer tray_look_;
	int tray_looks_ = 0;
	std::vector<std::pair<QAction*, const char*>> menu_words_;     // the tray menu's, but for "Play" (describe)
	void describe();                   // what plays, for the icon

	// A window, and how it was last seen.
	struct Watched {
		QPointer<QQuickWindow> window;
		QWindow::Visibility shown_as = QWindow::Windowed;   // the last way it was shown
		bool maximized = false;            // whether it was maximized when last windowed or maximized (what is kept, also from the whole screen)
		QRect normal;                      // its place and size when last neither maximized nor minimized
		bool placed = false;               // whether normal's place is known (Wayland never says it)
		QTimer note;                       // notes that a moment after a change: Windows says the size of a maximized window before it says that it is maximized
	};
	void watch(Watched& w, QQuickWindow* window, bool placed);
	static void bring(const Watched& w);
	void applyAbove();

	Playback* playback_;
	bool live_;
	Watched full_, mini_;
	bool mini_on_ = false;
	TrackNotes* notes_ = nullptr;
	std::unique_ptr<QSystemTrayIcon> icon_;
	std::unique_ptr<QMenu> menu_;
	QAction* play_ = nullptr;
	QAction* mini_action_ = nullptr;
	bool again_ = false;
	FrameColours frame_;
};
