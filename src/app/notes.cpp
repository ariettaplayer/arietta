// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/notes.h"

#include <QDBusArgument>
#include <QDBusMessage>
#include <QDBusMetaType>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QUrl>
#include <QVariantMap>

#include "app/playback.h"

// A picture as the notes' rules carry it in "image-data": width, height, bytes per row,
// whether it has opacity, bits per value, values per point, and the points.
struct NotePicture {
	int width = 0, height = 0, stride = 0;
	bool alpha = true;
	int bits = 8, channels = 4;
	QByteArray data;
};
Q_DECLARE_METATYPE(NotePicture)

QDBusArgument& operator<<(QDBusArgument& to, const NotePicture& p) {
	to.beginStructure();
	to << p.width << p.height << p.stride << p.alpha << p.bits << p.channels << p.data;
	to.endStructure();
	return to;
}

const QDBusArgument& operator>>(const QDBusArgument& from, NotePicture& p) {
	from.beginStructure();
	from >> p.width >> p.height >> p.stride >> p.alpha >> p.bits >> p.channels >> p.data;
	from.endStructure();
	return from;
}

namespace {

QDBusMessage call(const char* method) {
	return QDBusMessage::createMethodCall(QStringLiteral("org.freedesktop.Notifications"), QStringLiteral("/org/freedesktop/Notifications"),
	                                      QStringLiteral("org.freedesktop.Notifications"), QLatin1String(method));
}

}  // namespace

TrackNotes::TrackNotes(Playback* playback, const QDBusConnection& bus, QObject* parent) : QObject(parent), playback_(playback), bus_(bus) {
	qDBusRegisterMetaType<NotePicture>();
	timer_.setSingleShot(true);
	timer_.setInterval(450);
	connect(&timer_, &QTimer::timeout, this, &TrackNotes::show);
	connect(playback, &Playback::trackChanged, this, &TrackNotes::trackChanged);
}

void TrackNotes::setEnabled(bool enabled) {
	if (enabled == enabled_) return;
	enabled_ = enabled;
	if (!enabled) {
		timer_.stop();
		return;
	}
	// What plays when this is switched on needs no note: the listener is at the settings page.
	told_entry_ = playback_->playing() ? playback_->entryId() : 0;
	// Whether the service reads text as markup, asked once.
	auto* asked = new QDBusPendingCallWatcher(bus_.asyncCall(call("GetCapabilities")), this);
	connect(asked, &QDBusPendingCallWatcher::finished, this, [this, asked] {
		const QDBusPendingReply<QStringList> reply = *asked;
		if (!reply.isError()) markup_ = reply.value().contains(QStringLiteral("body-markup"));
		asked->deleteLater();
	});
}

void TrackNotes::setOwnPicture(const QImage& picture) {
	own_ = picture.isNull() ? QImage() : picture.convertToFormat(QImage::Format_RGBA8888);
}

void TrackNotes::trackChanged() {
	if (!enabled_) return;
	if (!playback_->playing()) {
		// Stopped: the track that comes when "play" is pressed again is worth a note again.
		timer_.stop();
		told_entry_ = 0;
		return;
	}
	if (playback_->entryId() == told_entry_) return;
	timer_.start();
}

void TrackNotes::show() {
	if (!enabled_ || !playback_->playing() || playback_->entryId() <= 0 || playback_->entryId() == told_entry_) return;
	told_entry_ = playback_->entryId();
	if (in_front_ && in_front_()) return;
	QStringList lines;
	if (!playback_->artist().isEmpty()) lines.push_back(playback_->artist());
	if (!playback_->albumTitle().isEmpty()) lines.push_back(playback_->albumTitle());
	send(playback_->title(), lines.join(QLatin1Char('\n')), playback_->coverFile());
}

void TrackNotes::showOne() {
	if (!enabled_) return;
	if (playback_->playing() && playback_->entryId() > 0) {
		QStringList lines;
		if (!playback_->artist().isEmpty()) lines.push_back(playback_->artist());
		if (!playback_->albumTitle().isEmpty()) lines.push_back(playback_->albumTitle());
		send(playback_->title(), lines.join(QLatin1Char('\n')), playback_->coverFile());
	} else {
		send(QStringLiteral("Arietta"), tr("A note like this one comes when a track begins while you are in another window."), {});
	}
}

void TrackNotes::send(const QString& title, const QString& text, const QString& picture) {
	QString body = text;
	if (markup_) body = body.toHtmlEscaped();
	QVariantMap hints;
	hints[QStringLiteral("desktop-entry")] = QStringLiteral(ARIETTA_APP_ID);
	hints[QStringLiteral("transient")] = true;                       // not kept among what was missed
	// Of the usual importance, not of low: desktops are free not to show what is marked as
	// unimportant (some never do, others let their user switch it off), and the listener
	// asked for these notes.
	hints[QStringLiteral("urgency")] = QVariant::fromValue<uchar>(1);
	hints[QStringLiteral("suppress-sound")] = true;
	// The picture as an address: the rules for these notes know a file by "file://", and a bare path only by custom.
	if (!picture.isEmpty()) {
		hints[QStringLiteral("image-path")] = QUrl::fromLocalFile(picture).toString();
	} else if (!own_.isNull()) {
		// Music without a picture: our mark, carried in the note itself (no file needed).
		NotePicture p;
		p.width = own_.width();
		p.height = own_.height();
		p.stride = (int)own_.bytesPerLine();
		p.data = QByteArray((const char*)own_.constBits(), own_.sizeInBytes());
		hints[QStringLiteral("image-data")] = QVariant::fromValue(p);
	}
	QDBusMessage note = call("Notify");
	note << QStringLiteral("Arietta") << last_note_ << QStringLiteral(ARIETTA_APP_ID) << title << body << QStringList() << hints << 5000;
	auto* sent = new QDBusPendingCallWatcher(bus_.asyncCall(note), this);
	connect(sent, &QDBusPendingCallWatcher::finished, this, [this, sent] {
		const QDBusPendingReply<uint> reply = *sent;
		if (!reply.isError()) last_note_ = reply.value();
		sent->deleteLater();
	});
}
