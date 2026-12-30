// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/listenbrainz.h"
#include "app/web_agent.h"

#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <algorithm>

#include "app/library_store.h"
#include "app/playback.h"
#include "engine/session.h"
#include "engine/radio.h"

using arietta::Library;
using arietta::Listened;

namespace {

constexpr size_t kBatch = 100;               // listens in one request (the service takes up to 1000)
constexpr int kLongestWait = 30 * 60 * 1000;

QString text(const std::string& s) { return QString::fromStdString(s); }


// The catalogue's ids as the service takes them: a refused id would refuse the whole listen, and
// tags hold whatever somebody typed.
QString uuid_or_nothing(const std::string& id) {
	static const QRegularExpression form(QStringLiteral("^[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}$"));
	const QString lower = text(id).trimmed().toLower();
	return form.match(lower).hasMatch() ? lower : QString();
}

QString isrc_or_nothing(const std::string& code) {
	static const QRegularExpression form(QStringLiteral("^[A-Z]{2}[A-Z0-9]{3}[0-9]{7}$"));
	QString c = text(code).trimmed().toUpper();
	c.remove(QLatin1Char('-'));
	return form.match(c).hasMatch() ? c : QString();
}

int header_number(QNetworkReply* reply, const char* name, int otherwise) {
	bool ok = false;
	const int n = reply->rawHeader(name).trimmed().toInt(&ok);
	return ok ? n : otherwise;
}

QString reason_of(QNetworkReply* reply, const WebBody& body) {
	const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
	if (status > 0) {
		const QJsonObject answer = QJsonDocument::fromJson(body.bytes).object();
		const QString error = answer.value(QStringLiteral("error")).toString().left(200);
		return error.isEmpty() ? ListenBrainz::tr("it answered %1").arg(status) : ListenBrainz::tr("it answered %1: %2").arg(status).arg(error);
	}
	return reply->errorString();
}

QString minutes(int ms) {
	const int m = std::max(1, (ms + 30000) / 60000);
	return ListenBrainz::tr("%n minute(s)", "", m);
}

}  // namespace

ListenBrainz::ListenBrainz(Playback* playback, LibraryStore* library, QObject* parent)
	: QObject(parent), playback_(playback), library_(library) {
	again_.setSingleShot(true);
	connect(&again_, &QTimer::timeout, this, &ListenBrainz::pump);
	// Said a few seconds into a track, so that going through the queue says nothing.
	playing_now_.setSingleShot(true);
	playing_now_.setInterval(5000);
	connect(&playing_now_, &QTimer::timeout, this, &ListenBrainz::sayPlayingNow);
	connect(playback_, &Playback::trackChanged, this, &ListenBrainz::trackChanged);
	connect(playback_, &Playback::progressChanged, this, &ListenBrainz::trackChanged);
	playback_->alsoWhenListened(this, [this](const Listened& what) { listened(what); });
	token_ = playback_->setting(QStringLiteral("listenbrainzToken")).toString();
	user_ = playback_->setting(QStringLiteral("listenbrainzUser")).toString();
	countWaiting();
	// What waits from before goes once the window is up (and the network, at a start of the computer).
	if (on()) later(3000);
}

ListenBrainz::~ListenBrainz() { playback_->alsoWhenListened(this, {}); }

void ListenBrainz::setAddress(const QString& api) {
	api_ = api;
	while (api_.endsWith(QLatin1Char('/'))) api_.chop(1);
}

void ListenBrainz::setRetry(int first_ms) { retry_ms_ = std::max(1, first_ms); }

QNetworkRequest ListenBrainz::request(const QString& path) const {
	QNetworkRequest r = web_request(QUrl(api_ + path));
	r.setRawHeader("Authorization", "Token " + token_.toUtf8());
	r.setTransferTimeout(30000);
	return r;
}

void ListenBrainz::say(const QString& words, bool failed) {
	said_ = words;
	failed_ = failed;
	emit changed();
}

void ListenBrainz::countWaiting() {
	int64_t n = 0;
	try {
		n = library_->own().waiting(kService);
	} catch (const std::exception&) {
	}
	if (n != waiting_) {
		waiting_ = (int)n;
		emit changed();
	}
}

void ListenBrainz::connectWith(const QString& given) {
	const QString token = given.trimmed();
	if (token.isEmpty() || busy()) return;
	if (token.size() > 200 || token.contains(QRegularExpression(QStringLiteral("[^0-9A-Za-z_-]")))) {
		say(ListenBrainz::tr("That is not a token. A token is a row of letters and figures, found on listenbrainz.org under Settings, User token."), true);
		return;
	}
	QNetworkRequest r = request(QStringLiteral("/1/validate-token"));
	r.setRawHeader("Authorization", "Token " + token.toUtf8());
	checking_ = net_.get(r);
	say(ListenBrainz::tr("Asking ListenBrainz about the token."), false);
	connect(checking_, &QNetworkReply::finished, this, [this, token, reply = checking_, body = web_read(checking_, kLongestWord)] {
		reply->deleteLater();
		if (reply != checking_) return;    // disconnected meanwhile
		checking_ = nullptr;
		const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
		const QJsonObject answer = QJsonDocument::fromJson(body->bytes).object();
		if (status == 200 && answer.value(QStringLiteral("valid")).toBool()) {
			const bool other = token_ != token;
			const QString user = answer.value(QStringLiteral("user_name")).toString().left(100);
			// In place of a token that is no longer taken: what waits is this account's only where it is
			// the same one's (names there are one whatever their capitals).
			const bool same_account = !on() || !other || (!user.isEmpty() && user.compare(user_, Qt::CaseInsensitive) == 0);
			const int dropped = same_account ? 0 : letGoOfWhatWaits();
			token_ = token;
			user_ = user;
			refused_ = false;
			failures_ = 0;
			playback_->setSetting(QStringLiteral("listenbrainzToken"), token_);
			playback_->setSetting(QStringLiteral("listenbrainzUser"), user_);
			QString words = user_.isEmpty() ? ListenBrainz::tr("Connected.") : ListenBrainz::tr("Connected as %1.").arg(user_);
			if (dropped > 0) words += QLatin1Char(' ') + tr("The %n listen(s) that waited for the account before will not be sent.", "", dropped);
			say(words, false);
			if (other) said_key_.clear();
			pump();
		} else if (status == 200 || status == 400 || status == 401) {
			say(ListenBrainz::tr("ListenBrainz does not know this token. Copy it again from listenbrainz.org, Settings, User token."), true);
		} else {
			say(ListenBrainz::tr("ListenBrainz could not be asked (%1). Try again later.").arg(status > 0 ? ListenBrainz::tr("it answered %1").arg(status) : reply->errorString()), true);
		}
	});
	emit changed();
}

void ListenBrainz::forget() {
	if (checking_) {
		QNetworkReply* reply = checking_;
		checking_ = nullptr;
		reply->abort();
	}
	if (sending_) {
		QNetworkReply* reply = sending_;
		sending_ = nullptr;
		reply->abort();
	}
	again_.stop();
	playing_now_.stop();
	token_.clear();
	user_.clear();
	refused_ = false;
	failures_ = 0;
	singles_ = 0;
	said_key_.clear();
	pending_key_.clear();
	playback_->setSetting(QStringLiteral("listenbrainzToken"), QString());
	playback_->setSetting(QStringLiteral("listenbrainzUser"), QString());
	const int dropped = letGoOfWhatWaits();
	say(dropped > 0 ? tr("Not connected. The %n listen(s) that were waiting will not be sent.", "", dropped) : tr("Not connected: nothing is sent."), false);
}

QJsonObject ListenBrainz::metadata(const QString& title, const QString& artist, const QString& album, double seconds, int64_t track) const {
	QJsonObject info{{"media_player", "Arietta"},
	                 {"media_player_version", ARIETTA_VERSION},
	                 {"submission_client", "Arietta"},
	                 {"submission_client_version", ARIETTA_VERSION}};
	if (seconds > 0) info["duration_ms"] = (qint64)(seconds * 1000 + 0.5);
	Library::TrackIds ids;
	bool known = false;
	if (track > 0) {
		try {
			known = library_->own().track_ids(track, ids);
		} catch (const std::exception&) {
		}
	}
	if (known) {
		const auto put = [&](const char* key, const QString& value) {
			if (!value.isEmpty()) info[QLatin1String(key)] = value;
		};
		put("recording_mbid", uuid_or_nothing(ids.recording));
		put("track_mbid", uuid_or_nothing(ids.release_track));
		put("release_mbid", uuid_or_nothing(ids.release));
		put("release_group_mbid", uuid_or_nothing(ids.release_group));
		put("isrc", isrc_or_nothing(ids.isrc));
		if (ids.track > 0) info["tracknumber"] = ids.track;
		if (ids.disc > 0) info["discnumber"] = ids.disc;
	}
	QJsonObject m{{"artist_name", artist.left(1000)}, {"track_name", title.left(1000)}, {"additional_info", info}};
	if (!album.trimmed().isEmpty()) m["release_name"] = album.left(1000);
	return m;
}

void ListenBrainz::listened(const Listened& what) {
	if (!on() || !what.counted || arietta::is_stream_url(what.path)) return;
	const QString title = text(what.title).trimmed(), artist = text(what.artist).trimmed();
	if (title.isEmpty() || artist.isEmpty()) return;
	// When it began: now, less the time it was heard (a pause in it makes that a little late).
	const qint64 at = QDateTime::currentSecsSinceEpoch() - (qint64)what.seconds;
	const QJsonObject listen{{"listened_at", at}, {"track_metadata", metadata(title, artist, text(what.album), what.duration, what.library_track)}};
	try {
		library_->own().post_later(kService, at, QJsonDocument(listen).toJson(QJsonDocument::Compact).toStdString());
	} catch (const std::exception&) {
		return;
	}
	countWaiting();
	pump();
}

void ListenBrainz::later(int ms) {
	again_.start(std::clamp(ms, 0, kLongestWait));
}

// What the service took, noted in the library as sent. Where the library cannot (its file held by
// another connection, the disk full), that is said and sending waits: the same listens go again
// later, and the service drops a listen it has (the same time and names).
bool ListenBrainz::noteSent(const std::vector<int64_t>& ids) {
	try {
		library_->own().sent(ids);
		return true;
	} catch (const std::exception& e) {
		say(tr("The library could not note what was sent (%1); sending goes on later.").arg(QString::fromUtf8(e.what())), true);
		later(retry_ms_);
		return false;
	}
}

// What waited was the account's that is gone. Where the library cannot let go of it now (held by a
// scan, a full disk), it is let go of before anything is sent again, so that an account connected
// later is never sent another's listens.
int ListenBrainz::letGoOfWhatWaits() {
	const int dropped = waiting_;
	playback_->setSetting(QStringLiteral("listenbrainzForgetUntil"), (qint64)QDateTime::currentSecsSinceEpoch());
	forgetWhatWaited();
	countWaiting();
	return dropped;
}

bool ListenBrainz::forgetWhatWaited() {
	const QVariant until = playback_->setting(QStringLiteral("listenbrainzForgetUntil"));
	if (!until.isValid() || until.isNull()) return true;
	try {
		library_->own().forget_outgoing(kService, until.toLongLong());
	} catch (const std::exception&) {
		return false;
	}
	playback_->setSetting(QStringLiteral("listenbrainzForgetUntil"), QVariant());
	countWaiting();
	return true;
}

void ListenBrainz::pump() {
	if (!on() || refused_ || sending_ || again_.isActive()) return;
	if (!forgetWhatWaited()) {
		later(retry_ms_);
		return;
	}
	std::vector<Library::Outgoing> batch;
	try {
		batch = library_->own().outgoing(kService, singles_ > 0 ? 1 : kBatch);
	} catch (const std::exception&) {
		return;
	}
	if (batch.empty()) return;
	QJsonArray payload;
	std::vector<int64_t> ids, unreadable;
	for (const Library::Outgoing& o : batch) {
		const QJsonDocument doc = QJsonDocument::fromJson(QByteArray::fromStdString(o.body));
		if (doc.isObject()) {
			payload.append(doc.object());
			ids.push_back(o.id);
		} else {
			unreadable.push_back(o.id);
		}
	}
	if (!unreadable.empty()) {
		if (!noteSent(unreadable)) return;
		countWaiting();
	}
	if (ids.empty()) {
		pump();
		return;
	}
	const QJsonObject all{{"listen_type", ids.size() == 1 ? "single" : "import"}, {"payload", payload}};
	QNetworkRequest r = request(QStringLiteral("/1/submit-listens"));
	r.setHeader(QNetworkRequest::ContentTypeHeader, QByteArrayLiteral("application/json"));
	sending_ = net_.post(r, QJsonDocument(all).toJson(QJsonDocument::Compact));
	connect(sending_, &QNetworkReply::finished, this, [this, reply = sending_, body = web_read(sending_, kLongestWord), ids] { tookBatch(reply, *body, ids); });
}

void ListenBrainz::tookBatch(QNetworkReply* reply, const WebBody& body, const std::vector<int64_t>& ids) {
	reply->deleteLater();
	if (reply != sending_) return;     // forgotten meanwhile
	sending_ = nullptr;
	const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
	const int left = header_number(reply, "X-RateLimit-Remaining", -1);
	// (Held to half an hour: the number is the service's, and seconds of more than 24 days do not
	// fit milliseconds in an int.)
	const int reset_ms = std::clamp(header_number(reply, "X-RateLimit-Reset-In", 10), 1, 1800) * 1000;
	if (status == 200) {
		failures_ = 0;
		if (singles_ > 0) --singles_;
		if (!noteSent(ids)) return;
		countWaiting();
		say(waiting_ == 0 ? ListenBrainz::tr("Everything heard is sent.") : tr("Sending: %n listen(s) still wait.", "", waiting_), false);
		if (left == 0) later(reset_ms);
		else pump();
		return;
	}
	if (status == 400) {
		// One of them is refused (and every one after it would be with it): one by one, then.
		if (ids.size() > 1) {
			singles_ = ids.size();
		} else {
			if (singles_ > 0) --singles_;
			if (!noteSent(ids)) return;
			countWaiting();
			say(ListenBrainz::tr("ListenBrainz refused one listen (%1); it is left out.").arg(reason_of(reply, body)), true);
		}
		pump();
		return;
	}
	if (status == 401 || status == 403) {
		refused_ = true;
		say(tr("ListenBrainz no longer takes the token, so nothing is sent: connect again with the token from listenbrainz.org.") + QLatin1Char(' ') + tr("%n listen(s) wait.", "", waiting_), true);
		return;
	}
	if (status == 429) {
		later(reset_ms);
		return;
	}
	// Not reached, or not well: again later, waiting longer each time.
	++failures_;
	const int wait = (int)std::min<qint64>((qint64)retry_ms_ << std::min(failures_ - 1, 20), kLongestWait);
	say(tr("%n listen(s) wait: ListenBrainz cannot be reached (%1). Trying again in %2.", "", waiting_).arg(reason_of(reply, body)).arg(minutes(wait)), true);
	later(wait);
}

QString ListenBrainz::nowKey() const {
	if (!playback_->playing() || playback_->paused() || playback_->live()) return {};
	return playback_->title() + QLatin1Char('\n') + playback_->artist() + QLatin1Char('\n') + playback_->albumTitle();
}

void ListenBrainz::trackChanged() {
	if (!on()) return;
	const QString key = nowKey();
	if (key.isEmpty()) {
		// Paused, or nothing plays: what was about to be said waits for the music to go on.
		playing_now_.stop();
		pending_key_.clear();
		return;
	}
	if (key == said_key_ || key == pending_key_) return;
	pending_key_ = key;
	playing_now_.start();
}

void ListenBrainz::sayPlayingNow() {
	const QString key = nowKey();
	if (!on() || refused_ || key.isEmpty() || key != pending_key_) return;
	said_key_ = key;
	pending_key_.clear();
	const QString title = playback_->title().trimmed(), artist = playback_->artist().trimmed();
	if (title.isEmpty() || artist.isEmpty()) return;
	const QJsonObject listen{{"track_metadata", metadata(title, artist, playback_->albumTitle(), playback_->duration(), playback_->trackId())}};
	QNetworkRequest r = request(QStringLiteral("/1/submit-listens"));
	r.setHeader(QNetworkRequest::ContentTypeHeader, QByteArrayLiteral("application/json"));
	// Nothing is done with the answer: "playing now" is worth nothing later.
	QNetworkReply* reply = net_.post(r, QJsonDocument(QJsonObject{{"listen_type", "playing_now"}, {"payload", QJsonArray{listen}}}).toJson(QJsonDocument::Compact));
	web_read(reply, kLongestWord);
	connect(reply, &QNetworkReply::finished, reply, &QObject::deleteLater);
}
