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
#include <QObject>
#include <QPointer>
#include <QRect>
#include <QString>
#include <QTimer>
#include <QVariantMap>
#include <QWindow>

#include <memory>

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

	// Before it is shown: its size then is its normal one, and so is its place if `placed`.
	void setWindow(QQuickWindow* window, bool placed = false);
	// The window's place, size and whether it is maximized, to be kept between starts
	// (window_place.h): as it was last seen neither minimized nor hidden.
	QVariantMap windowKept() const;
	// Brings the window to the front, as it was before it was minimized or hidden (maximized if
	// it was: Qt's showNormal() would bring it back at its normal size). `token`: what the desktop gave whoever asks as proof
	// that the listener just did something (see instance.h); empty: none.
	Q_INVOKABLE void showWindow(const QString& token = {});
	// Ends the program and begins it afresh (main.cpp), for what only a start can change: the
	// text size. The queue and the place are kept as at any end.
	Q_INVOKABLE void startAgain();
	bool startsAgain() const { return again_; }

signals:
	void changed();

private:
	void applyTray();
	void describe();                   // what plays, for the icon

	Playback* playback_;
	bool live_;
	QPointer<QQuickWindow> window_;
	QWindow::Visibility shown_as_ = QWindow::Windowed;   // the last way it was shown
	QRect normal_;                     // its place and size when last neither maximized nor minimized
	bool placed_ = false;              // whether normal_'s place is known (Wayland never says it)
	QTimer note_place_;                // notes that a moment after a change: Windows says the size of a maximized window before it says that it is maximized
	TrackNotes* notes_ = nullptr;
	std::unique_ptr<QSystemTrayIcon> icon_;
	std::unique_ptr<QMenu> menu_;
	QAction* play_ = nullptr;
	bool again_ = false;
};
