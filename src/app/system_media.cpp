// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/system_media.h"

#include "app/playback.h"
#include "app/row_model.h"

#include <algorithm>
#include <cmath>

SystemMedia::SystemMedia(Playback* playback, QObject* parent) : QObject(parent), playback_(playback) {
	for (auto changed : {&Playback::trackChanged, &Playback::statusChanged, &Playback::queueChanged, &Playback::coverFileChanged, &Playback::progressChanged})
		connect(playback, changed, this, &SystemMedia::look);
}

SystemMedia::~SystemMedia() = default;

void SystemMedia::setPanel(std::unique_ptr<SystemMediaPanel> panel) {
	panel_ = std::move(panel);
	first_ = true;
	look();
}

SystemMediaState SystemMedia::now() const {
	SystemMediaState s;
	s.status = !playback_->playing() ? SystemMediaState::Stopped : playback_->paused() ? SystemMediaState::Paused : SystemMediaState::Playing;
	s.can_go = playback_->queue()->count() > 0;
	s.entry = playback_->playing() ? playback_->entryId() : 0;
	// Nothing plays and the queue waits (after a start, after "stop"): the entry "play" begins
	// with is shown, as paused at its beginning. A system shows and hands its play key only to a
	// player that says what it has: told "stopped" with nothing to show, Windows started its own
	// player at that key.
	if (const arietta::QueueItem* waiting = playback_->waitingEntry(); !playback_->playing() && waiting) {
		s.status = SystemMediaState::Paused;
		s.entry = (qint64)waiting->id;
		s.title = QString::fromStdString(waiting->title);
		s.artist = QString::fromStdString(waiting->artist);
		s.album = QString::fromStdString(waiting->album);
		s.duration = std::max(0.0, waiting->seconds);
	} else if (s.entry > 0) {
		s.title = playback_->title();
		s.artist = playback_->artist();
		s.album = playback_->albumTitle();
		s.picture = playback_->coverFile();
		s.duration = playback_->live() ? 0.0 : std::max(0.0, playback_->duration());
		s.position = std::max(0.0, playback_->position());
		s.can_seek = s.duration > 0;
	}
	s.rate = playback_->pace();
	return s;
}

void SystemMedia::look() {
	if (!panel_) return;
	const SystemMediaState s = now();
	int changed = 0;
	if (first_) changed = SystemMediaPanel::Track | SystemMediaPanel::Status | SystemMediaPanel::Timeline;
	if (s.entry != shown_.entry || s.title != shown_.title || s.artist != shown_.artist || s.album != shown_.album || s.picture != shown_.picture)
		changed |= SystemMediaPanel::Track;
	if (s.status != shown_.status || s.can_go != shown_.can_go || s.can_seek != shown_.can_seek) changed |= SystemMediaPanel::Status;
	// The controls run their own clock from the place, the speed and whether it plays, so the
	// place is said again only where it did not go on as they would count it: a jump. Between
	// two looks (four a second while it plays) it moves by a quarter of a second times the speed.
	const bool jumped = std::fabs(s.position - last_position_) > 1.5 * std::max(1.0, s.rate);
	last_position_ = s.position;
	if ((changed & (SystemMediaPanel::Track | SystemMediaPanel::Status)) || jumped || s.duration != shown_.duration || s.rate != shown_.rate)
		changed |= SystemMediaPanel::Timeline;
	first_ = false;
	if (!changed) return;
	shown_ = s;
	panel_->show(s, changed);
}

void SystemMedia::press(int button) {
	switch (button) {
	case SystemMediaPanel::Play:
		if (!playback_->playing() || playback_->paused()) playback_->togglePause();
		break;
	case SystemMediaPanel::Pause:
		if (playback_->playing() && !playback_->paused()) playback_->togglePause();
		break;
	case SystemMediaPanel::Stop: playback_->stop(); break;
	case SystemMediaPanel::Next: playback_->next(); break;
	case SystemMediaPanel::Previous: playback_->previous(); break;
	default: break;
	}
}

void SystemMedia::seekTo(double seconds) {
	if (!playback_->playing() || playback_->live() || playback_->duration() <= 0 || !std::isfinite(seconds)) return;
	playback_->seek(std::clamp(seconds, 0.0, playback_->duration()));
}

#ifndef _WIN32
std::unique_ptr<SystemMediaPanel> system_media_panel(quintptr, QObject*) { return nullptr; }
#endif
