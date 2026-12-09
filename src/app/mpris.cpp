// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/mpris.h"

#include <QCoreApplication>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QUrl>

#include <algorithm>
#include <cmath>

#include "app/playback.h"

namespace {

const QString kPath = QStringLiteral("/org/mpris/MediaPlayer2");
const QString kPlayer = QStringLiteral("org.mpris.MediaPlayer2.Player");

}  // namespace

// The kinds of file, by the names the desktop has for them (the same list as in the desktop entry).
QStringList MprisRoot::kinds() const {
	return {QStringLiteral("audio/flac"),     QStringLiteral("audio/mpeg"),     QStringLiteral("audio/mp4"),         QStringLiteral("audio/aac"),
	        QStringLiteral("audio/ogg"),      QStringLiteral("audio/opus"),     QStringLiteral("audio/vnd.wave"),    QStringLiteral("audio/x-wav"),
	        QStringLiteral("audio/x-aiff"),   QStringLiteral("audio/x-ape"),    QStringLiteral("audio/x-wavpack"),   QStringLiteral("audio/x-ms-wma"),
	        QStringLiteral("audio/x-dsf"),    QStringLiteral("audio/x-dff"),    QStringLiteral("audio/matroska"),    QStringLiteral("audio/x-musepack"),
	        QStringLiteral("audio/x-tta"),    QStringLiteral("audio/x-mpegurl"), QStringLiteral("application/x-cue"), QStringLiteral("application/vnd.efi.iso"),
	        QStringLiteral("audio/x-mod"),    QStringLiteral("audio/x-xm"),     QStringLiteral("audio/x-it"),        QStringLiteral("audio/x-s3m"),
	        QStringLiteral("audio/x-scpls"),  QStringLiteral("application/xspf+xml")};
}

void MprisRoot::Raise() { emit raiseAsked(); }
void MprisRoot::Quit() { QCoreApplication::quit(); }

MprisPlayer::MprisPlayer(QObject* parent, Playback* playback) : QDBusAbstractAdaptor(parent), playback_(playback) {
	connect(playback, &Playback::trackChanged, this, [this] { tell({"PlaybackStatus", "Metadata", "CanGoNext", "CanGoPrevious", "CanPlay", "CanPause", "CanSeek"}); });
	connect(playback, &Playback::queueChanged, this, [this] { tell({"Shuffle", "CanGoNext", "CanGoPrevious", "CanPlay", "CanPause"}); });
	connect(playback, &Playback::statusChanged, this, [this] { tell({"PlaybackStatus", "LoopStatus", "Volume"}); });
	connect(playback, &Playback::coverFileChanged, this, [this] { tell({"Metadata"}); });
	connect(playback, &Playback::lyricsChanged, this, [this] { tell({"Metadata"}); });
	// The place in the track is asked for by whoever wants it; a jump is announced.
	connect(playback, &Playback::progressChanged, this, [this] {
		const double now = playback_->position();
		if (std::fabs(now - last_position_) > 1.5 * std::max(1.0, playback_->pace())) emit Seeked((qlonglong)(now * 1e6));
		last_position_ = now;
		if (rate() != last_rate_) {
			last_rate_ = rate();
			tell({"Rate"});
		}
	});
}

void MprisPlayer::tell(const QStringList& properties) {
	QVariantMap changed;
	for (const QString& name : properties) changed[name] = property(name.toUtf8().constData());
	QDBusMessage signal = QDBusMessage::createSignal(kPath, QStringLiteral("org.freedesktop.DBus.Properties"), QStringLiteral("PropertiesChanged"));
	signal << kPlayer << changed << QStringList();
	QDBusConnection::sessionBus().send(signal);
}

QString MprisPlayer::playbackStatus() const {
	return !playback_->playing() ? QStringLiteral("Stopped") : playback_->paused() ? QStringLiteral("Paused") : QStringLiteral("Playing");
}

QString MprisPlayer::loopStatus() const {
	return playback_->repeat() == 2 ? QStringLiteral("Track") : playback_->repeat() == 1 ? QStringLiteral("Playlist") : QStringLiteral("None");
}

void MprisPlayer::setLoopStatus(const QString& status) { playback_->setRepeat(status == "Track" ? 2 : status == "Playlist" ? 1 : 0); }
double MprisPlayer::rate() const { return playback_->pace(); }
double MprisPlayer::minimumRate() const { return playback_->speedPossible() ? arietta::SpeedSetting::kLowest : 1.0; }
double MprisPlayer::maximumRate() const { return playback_->speedPossible() ? arietta::SpeedSetting::kHighest : 1.0; }
void MprisPlayer::setRate(double rate) {
	// "A value of 0.0 should not be set by the client. If it is, the media player should act as
	// though Pause was called."
	if (rate <= 0.0) Pause();
	else if (playback_->speedPossible()) playback_->setSpeedNow(rate);   // music's or talk's, as what plays is
}

bool MprisPlayer::shuffle() const { return playback_->shuffle(); }
void MprisPlayer::setShuffle(bool shuffle) {
	if (shuffle != playback_->shuffle()) playback_->toggleShuffle();
}

QDBusObjectPath MprisPlayer::trackPath() const {
	// Every entry of the queue has a number of its own; "NoTrack" is the name for none.
	const qint64 entry = playback_->entryId();
	return QDBusObjectPath(entry > 0 ? QStringLiteral("/org/arietta/entry/%1").arg(entry) : QStringLiteral("/org/mpris/MediaPlayer2/TrackList/NoTrack"));
}

QVariantMap MprisPlayer::metadata() const {
	QVariantMap m;
	m[QStringLiteral("mpris:trackid")] = QVariant::fromValue(trackPath());
	if (playback_->entryId() <= 0) return m;
	m[QStringLiteral("mpris:length")] = (qlonglong)(playback_->duration() * 1e6);
	m[QStringLiteral("xesam:title")] = playback_->title();
	if (!playback_->artist().isEmpty()) m[QStringLiteral("xesam:artist")] = QStringList{playback_->artist()};
	if (!playback_->albumTitle().isEmpty()) m[QStringLiteral("xesam:album")] = playback_->albumTitle();
	// The words of the song, for a widget that shows them.
	if (!playback_->lyrics().isEmpty()) m[QStringLiteral("xesam:asText")] = playback_->lyricsText();
	const QString picture = playback_->coverFile();
	if (!picture.isEmpty()) m[QStringLiteral("mpris:artUrl")] = QUrl::fromLocalFile(picture).toString();
	return m;
}

// The desktop's volume runs from 0 to 1 as a factor; ours is in decibels below full.
double MprisPlayer::volume() const {
	const double db = playback_->volumeDb();
	return db <= -100.0 ? 0.0 : std::pow(10.0, db / 20.0);
}

void MprisPlayer::setVolume(double volume) { playback_->setVolumeDb(volume <= 0.001 ? -100.0 : std::min(0.0, 20.0 * std::log10(volume))); }
qlonglong MprisPlayer::position() const { return (qlonglong)(playback_->position() * 1e6); }
bool MprisPlayer::canGo() const { return playback_->queue()->count() > 0; }
bool MprisPlayer::canSeek() const { return playback_->playing() && playback_->duration() > 0; }

void MprisPlayer::Next() { playback_->next(); }
void MprisPlayer::Previous() { playback_->previous(); }
void MprisPlayer::Pause() {
	if (playback_->playing() && !playback_->paused()) playback_->togglePause();
}
void MprisPlayer::PlayPause() { playback_->togglePause(); }
void MprisPlayer::Stop() { playback_->stop(); }
void MprisPlayer::Play() {
	if (!playback_->playing() || playback_->paused()) playback_->togglePause();
}
void MprisPlayer::OpenUri(const QString& uri) { playback_->open({QUrl(uri)}, 0); }
void MprisPlayer::Seek(qlonglong offset) { playback_->seek(std::max(0.0, playback_->position() + (double)offset / 1e6)); }
void MprisPlayer::SetPosition(const QDBusObjectPath& track, qlonglong position) {
	if (track == trackPath() && position >= 0) playback_->seek((double)position / 1e6);
}

bool start_mpris(QObject* owner, Playback* playback, MprisRoot** root) {
	QDBusConnection bus = QDBusConnection::sessionBus();
	if (!bus.isConnected()) return false;
	auto* object = new QObject(owner);
	auto* program = new MprisRoot(object);
	new MprisPlayer(object, playback);
	if (root) *root = program;
	if (!bus.registerObject(kPath, object, QDBusConnection::ExportAdaptors)) return false;
	// A second Arietta gets a name of its own, as the rules for this interface say.
	if (!bus.registerService(QStringLiteral("org.mpris.MediaPlayer2.arietta")))
		return bus.registerService(QStringLiteral("org.mpris.MediaPlayer2.arietta.instance%1").arg(QCoreApplication::applicationPid()));
	return true;
}
