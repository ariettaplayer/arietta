// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// A note from the desktop when another track begins: its title, who it is by, the album and
// its picture, shown by the desktop's own notification service (org.freedesktop.Notifications,
// over the session bus) wherever that puts such things.
//
// - Off unless the listener switches it on, and never while Arietta's own window is in front:
//   the window says the same already.
// - One note at a time: the next one takes the place of the one before, and each goes away
//   by itself after a few seconds without being kept in the desktop's list of what was missed.
// - It waits a moment after the track began, so that pressing "next" five times shows one
//   note, and so that the picture is there.
// - No sound, and nothing to click.
#include <QDBusConnection>
#include <QImage>
#include <QObject>
#include <QTimer>

#include <functional>

class Playback;

class TrackNotes : public QObject {
	Q_OBJECT

public:
	TrackNotes(Playback* playback, const QDBusConnection& bus, QObject* parent = nullptr);
	bool enabled() const { return enabled_; }
	void setEnabled(bool enabled);
	// One note now, whatever is in front: for the moment the listener switches notes on, so
	// that they see one (and see that the desktop shows them at all). About the track that
	// plays, or saying what such notes are if nothing does.
	void showOne();
	// Asked before each note: true if the listener is looking at the app already.
	void setInFront(std::function<bool()> in_front) { in_front_ = std::move(in_front); }
	// How long after a track began its note is shown, in milliseconds.
	void setDelay(int ms) { timer_.setInterval(ms); }
	// The picture for a note about music that has none of its own: Arietta's mark. Without
	// one the desktop shows whatever it has for "no picture" (a blank sheet of paper, on one
	// desktop), since the icon's name means nothing to it while Arietta is not installed.
	void setOwnPicture(const QImage& picture);

private:
	void trackChanged();
	void show();
	void send(const QString& title, const QString& body, const QString& picture);

	Playback* playback_;
	QDBusConnection bus_;
	QTimer timer_;
	std::function<bool()> in_front_;
	bool enabled_ = false;
	bool markup_ = true;               // the service reads the text as markup: "&" and "<" must be written out
	QImage own_;                       // red, green, blue and opacity, a byte each
	qint64 told_entry_ = 0;            // the entry of the queue the last note was about
	uint last_note_ = 0;               // the service's number for it: the next one replaces it
};
