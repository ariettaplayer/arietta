// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The computer does not go to sleep by itself while music plays (also where the music is heard on
// another device, which this computer sends it to).
//
// - Only while something is really heard: a pause, a stop and the end of the queue let the
//   computer sleep again a few seconds later (so a change of output, which stops the music for a
//   moment, is no end). A player that is only open keeps nothing awake.
// - Sleep alone: the screen goes dark and is locked as the listener has set it, and whoever puts
//   the computer to sleep by hand does so.
// - On unless the listener says otherwise (the setting "stayAwake").
#include <QObject>
#include <QString>
#include <QTimer>
#include <memory>

class Playback;

// How a system is asked. Both are called in the window's thread, by turns, and never wait.
class AwakeHold {
public:
	virtual ~AwakeHold() = default;            // (lets go)
	virtual void hold(const QString& why) = 0;   // `why`: shown by desktops that list what keeps them awake
	virtual void release() = 0;
};

class StayAwake : public QObject {
	Q_OBJECT
public:
	StayAwake(Playback* playback, std::unique_ptr<AwakeHold> hold, QObject* parent = nullptr);
	~StayAwake() override;
	bool held() const { return held_; }
	// How long after the music stopped the computer may sleep again, in milliseconds.
	void setDelay(int ms) { later_.setInterval(ms); }

private:
	void look();
	bool wanted() const;
	void letGo();
	Playback* playback_;
	std::unique_ptr<AwakeHold> hold_;
	QTimer later_;
	bool held_ = false;
};

// This system's way, or nothing where there is none.
std::unique_ptr<AwakeHold> system_awake_hold();
