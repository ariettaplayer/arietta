// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The system's own media controls, where a system has them apart from MPRIS (mpris.h). On
// Windows: the overlay that comes with the keyboard's media and volume keys, the media in the
// quick settings and on the lock screen; and the media keys themselves, which reach a program
// that has no keyboard focus only through these controls. SystemMedia follows the playback and
// tells a panel what to show when it changed; the panel hands back what the listener pressed.
// Windows' panel is system_media_windows.cpp; the tests give one of their own.
#include <QObject>
#include <QString>
#include <memory>

class Playback;

// What the system's controls show.
struct SystemMediaState {
	enum Status { Stopped, Playing, Paused };
	Status status = Stopped;
	qint64 entry = 0;            // the entry of the queue shown (0: nothing)
	QString title, artist, album;
	QString picture;             // a file of the album's picture, or nothing
	double duration = 0;         // seconds; 0 where it has no length (a station)
	double position = 0;         // seconds
	double rate = 1;             // the speed it plays at (speed.h)
	bool can_go = false;         // something in the queue: play, next, previous
	bool can_seek = false;
};

class SystemMediaPanel {
public:
	enum Part { Track = 1, Status = 2, Timeline = 4 };
	enum Button { Play, Pause, Stop, Next, Previous };
	virtual ~SystemMediaPanel() = default;
	// `changed` is the parts that are not what was shown before (all of them the first time);
	// `now` is the whole of what is to be shown.
	virtual void show(const SystemMediaState& now, int changed) = 0;
};

class SystemMedia : public QObject {
	Q_OBJECT
public:
	explicit SystemMedia(Playback* playback, QObject* parent = nullptr);
	~SystemMedia() override;
	// The panel to show it in, which is shown everything at once; nothing takes it away.
	void setPanel(std::unique_ptr<SystemMediaPanel> panel);
	SystemMediaState now() const;
public slots:
	// What the listener pressed (a SystemMediaPanel::Button), and a place asked for on the
	// controls' time line. Called in the window's thread.
	void press(int button);
	void seekTo(double seconds);

private:
	void look();
	Playback* playback_;
	std::unique_ptr<SystemMediaPanel> panel_;
	SystemMediaState shown_;
	bool first_ = true;
	double last_position_ = 0;
};

// The panel of this system for the program's window (its native handle), which hands what is
// pressed to `asks` (press, seekTo, queued into its thread). Nothing where the system has no
// such controls or they cannot be had (Linux has MPRIS instead).
std::unique_ptr<SystemMediaPanel> system_media_panel(quintptr window, QObject* asks);
