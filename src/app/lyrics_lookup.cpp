// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "lyrics_lookup.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QSaveFile>
#include <QUrlQuery>

#include <cmath>
#include <memory>

#include "library/text.h"
#include "playback.h"
#include "web_agent.h"

namespace {

constexpr qint64 kLargest = 1 << 20;           // what is read of an answer at most
constexpr int kWait = 20000;                   // ms for an answer

std::string folded(const QString& s) { return arietta::fold(s.toStdString()); }

QString text_of(const QJsonValue& v) { return v.isString() ? v.toString() : QString(); }

}  // namespace

QString kept_lyrics_name(const arietta::TrackRef& ref) {
	const QByteArray key = QByteArray::fromStdString(ref.path) + '\n' + QByteArray::number(ref.subtrack) + '\n' +
	                       (ref.area == arietta::TrackRef::Area::Multichannel ? "multichannel" : "stereo");
	return QString::fromLatin1(QCryptographicHash::hash(key, QCryptographicHash::Sha1).toHex()) + QStringLiteral(".lrc");
}

QJsonObject pick_lyrics_record(const QJsonArray& records, const QString& title, const QString& artist, double seconds, bool& timed) {
	timed = false;
	const std::string want_title = folded(title), want_artist = folded(artist);
	if (want_title.empty()) return {};
	QJsonObject near_untimed, any_words;
	for (const QJsonValue& v : records) {
		if (!v.isObject()) continue;
		const QJsonObject r = v.toObject();
		if (r.value(QStringLiteral("instrumental")).toBool()) continue;
		if (folded(text_of(r.value(QStringLiteral("trackName")))) != want_title) continue;
		if (folded(text_of(r.value(QStringLiteral("artistName")))) != want_artist) continue;
		const bool has_times = !text_of(r.value(QStringLiteral("syncedLyrics"))).trimmed().isEmpty();
		const bool has_words = has_times || !text_of(r.value(QStringLiteral("plainLyrics"))).trimmed().isEmpty();
		if (!has_words) continue;
		const double length = r.value(QStringLiteral("duration")).toDouble();
		const bool near = seconds > 0 && length > 0 && std::abs(length - seconds) <= 2.0;
		if (near && has_times) {
			timed = true;
			return r;
		}
		if (near && near_untimed.isEmpty()) near_untimed = r;
		if (any_words.isEmpty()) any_words = r;
	}
	if (!near_untimed.isEmpty()) return near_untimed;
	return any_words;
}

LyricsLookup::LyricsLookup(Playback* playback, QObject* parent) : QObject(parent), playback_(playback) {
	// Another song: what was said of the last one goes (unless the question is still out).
	connect(playback_, &Playback::trackChanged, this, [this] {
		if (!busy() && !said_.isEmpty()) say({}, false);
	});
}

LyricsLookup::~LyricsLookup() {
	if (reply_) reply_->abort();
}

void LyricsLookup::say(const QString& words, bool failed) {
	said_ = words;
	failed_ = failed;
	emit changed();
}

void LyricsLookup::lookUp() {
	if (busy()) return;
	if (wait_ms_ > 0 && since_told_to_wait_.elapsed() < wait_ms_) {
		const int left = (int)std::ceil((wait_ms_ - since_told_to_wait_.elapsed()) / 1000.0);
		say(tr("LRCLIB asked Arietta to wait %n second(s) before asking again.", "", left), true);
		return;
	}
	if (!playback_->lyricsRef(ref_)) {
		say(tr("There is no song to look up words for."), true);
		return;
	}
	title_ = playback_->title();
	artist_ = playback_->artist();
	album_ = playback_->albumTitle();
	seconds_ = playback_->duration();
	if (title_.trimmed().isEmpty() || artist_.trimmed().isEmpty()) {
		say(tr("LRCLIB finds songs by their title and artist, and this one's are not known."), true);
		return;
	}
	QList<std::pair<QString, QString>> query = {{QStringLiteral("track_name"), title_}, {QStringLiteral("artist_name"), artist_}};
	if (!album_.isEmpty()) query.push_back({QStringLiteral("album_name"), album_});
	if (seconds_ >= 1 && seconds_ <= 3600) query.push_back({QStringLiteral("duration"), QString::number((int)std::lround(seconds_))});
	ask(QStringLiteral("/api/get"), query, [this](int status, const QByteArray& body) {
		const QJsonDocument doc = QJsonDocument::fromJson(body);
		if (status == 200 && doc.isObject()) {
			const QJsonObject r = doc.object();
			if (r.value(QStringLiteral("instrumental")).toBool()) {
				say(tr("LRCLIB knows this song as one without words."), false);
				return;
			}
			take(r, !text_of(r.value(QStringLiteral("syncedLyrics"))).trimmed().isEmpty());
			return;
		}
		if (status != 404) {
			say(tr("LRCLIB gave an answer Arietta does not understand (%1).").arg(status), true);
			return;
		}
		// Not under that length (or album): its records of the song, whatever their length.
		ask(QStringLiteral("/api/search"), {{QStringLiteral("track_name"), title_}, {QStringLiteral("artist_name"), artist_}}, [this](int status, const QByteArray& body) {
			const QJsonDocument doc = QJsonDocument::fromJson(body);
			if (status != 200 || !doc.isArray()) {
				say(tr("LRCLIB gave an answer Arietta does not understand (%1).").arg(status), true);
				return;
			}
			bool timed = false;
			const QJsonObject r = pick_lyrics_record(doc.array(), title_, artist_, seconds_, timed);
			if (r.isEmpty()) {
				say(tr("LRCLIB has no words for this song (yet: it looks for songs it was asked about)."), false);
				return;
			}
			take(r, timed);
		});
	});
}

void LyricsLookup::ask(const QString& path, const QList<std::pair<QString, QString>>& query, std::function<void(int, const QByteArray&)> then) {
	QUrl url(address_ + path);
	QUrlQuery q;
	for (const auto& [key, value] : query) q.addQueryItem(key, QString::fromLatin1(QUrl::toPercentEncoding(value)));
	url.setQuery(q);
	QNetworkRequest request(url);
	request.setHeader(QNetworkRequest::UserAgentHeader, web_agent());
	request.setTransferTimeout(kWait);
	request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
	QNetworkReply* reply = net_.get(request);
	reply_ = reply;
	say(tr("Asking LRCLIB…"), false);
	// The answer is read as it comes and let go of once it is longer than words can be (or at once,
	// where it says it will be). Qt reads on a thread of its own, faster than this one hears of it,
	// so its buffer is small: it stops reading while that is full. Cut off, the answer was said to
	// be one "Arietta does not understand"; held to the end, it was all in memory first.
	reply->setReadBufferSize(256 << 10);
	auto body = std::make_shared<QByteArray>();
	const auto take = [reply, body] {
		if (reply->property("cut").toBool()) return;
		const qint64 told = reply->header(QNetworkRequest::ContentLengthHeader).toLongLong();
		if (told <= kLargest) body->append(reply->readAll());
		if (told > kLargest || body->size() > kLargest) {
			reply->setProperty("cut", true);
			body->clear();
			reply->abort();
		}
	};
	connect(reply, &QNetworkReply::readyRead, this, take);
	connect(reply, &QNetworkReply::finished, this, [this, reply, body, take, then = std::move(then)] {
		reply->deleteLater();
		reply_ = nullptr;
		take();
		if (reply->property("cut").toBool()) {
			say(tr("LRCLIB's answer was too long to be words of a song."), true);
			return;
		}
		const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
		if (status == 429) {
			// Its rule: nothing more before the time it names (a minute where it names none).
			bool ok = false;
			const int seconds = reply->rawHeader("Retry-After").trimmed().toInt(&ok);
			wait_ms_ = (ok && seconds > 0 ? std::min(seconds, 3600) : 60) * 1000;
			since_told_to_wait_.start();
			say(tr("LRCLIB asked Arietta to wait %n second(s) before asking again.", "", (int)(wait_ms_ / 1000)), true);
			return;
		}
		if (reply->error() != QNetworkReply::NoError && status == 0) {
			say(tr("LRCLIB could not be reached: %1").arg(reply->errorString()), true);
			return;
		}
		then(status, *body);
	});
}

void LyricsLookup::take(const QJsonObject& record, bool timed) {
	const QString words = text_of(record.value(timed ? QStringLiteral("syncedLyrics") : QStringLiteral("plainLyrics"))).trimmed();
	if (words.isEmpty()) {
		say(tr("LRCLIB has no words for this song (yet: it looks for songs it was asked about)."), false);
		return;
	}
	const QString folder = playback_->lyricsFolder();
	QDir().mkpath(folder);
	QSaveFile file(folder + QLatin1Char('/') + kept_lyrics_name(ref_));
	if (!file.open(QIODevice::WriteOnly) || file.write(words.toUtf8() + '\n') < 0 || !file.commit()) {
		say(tr("The words were found but could not be kept: %1").arg(file.errorString()), true);
		return;
	}
	say(timed ? tr("Found in LRCLIB, with the times the lines are sung at.") : tr("Found in LRCLIB, without times."), false);
	playback_->lookForLyricsAgain();
}

void LyricsLookup::forget() {
	arietta::TrackRef ref;
	if (!playback_->lyricsRef(ref)) return;
	QFile::remove(playback_->lyricsFolder() + QLatin1Char('/') + kept_lyrics_name(ref));
	say({}, false);
	playback_->lookForLyricsAgain();
}
