// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/lastfm.h"
#include "app/web_agent.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDesktopServices>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QUrl>
#include <QUrlQuery>
#include <algorithm>

#include "app/library_store.h"
#include "app/playback.h"
#include "engine/radio.h"
#include "engine/session.h"
#include "lastfm_key.h"   // generated: the project's key, or nothing (CMakeLists.txt)

using arietta::Library;
using arietta::Listened;

namespace {

constexpr size_t kBatch = 50;                  // Last.fm takes up to 50 scrobbles in one request
constexpr int kLongestWait = 30 * 60 * 1000;
constexpr qint64 kAskSessionFor = 10 * 60;     // seconds the listener has to allow Arietta

QString text(const std::string& s) { return QString::fromStdString(s); }

// Last.fm's error codes that matter here (last.fm/api/errorcodes).
enum : int {
	kInvalidParameters = 6,
	kInvalidSession = 9,
	kInvalidKey = 10,
	kOffline = 11,
	kInvalidSignature = 13,
	kNotAllowedYet = 14,
	kTokenExpired = 15,
	kTemporarily = 16,
	kKeySuspended = 26,
	kRateLimit = 29,
};
// Why a scrobble was ignored ("ignoredMessage"): so many a day, and no more until the next.
constexpr int kDailyLimit = 5;

int error_of(const QJsonObject& answer) { return answer.value(QStringLiteral("error")).toInt(0); }

QString reason_of(QNetworkReply* reply, const QJsonObject& answer) {
	const QString message = answer.value(QStringLiteral("message")).toString().left(200);
	if (!message.isEmpty()) return message;
	const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
	if (status > 0) return LastFm::tr("it answered %1").arg(status);
	return reply->errorString();
}

QString minutes(int ms) {
	const int m = std::max(1, (ms + 30000) / 60000);
	return LastFm::tr("%n minute(s)", "", m);
}

}  // namespace

QString LastFm::signature(const std::map<QString, QString>& params, const QString& secret) {
	QByteArray all;
	for (const auto& [name, value] : params) {
		if (name == QLatin1String("format") || name == QLatin1String("callback")) continue;
		all += name.toUtf8();
		all += value.toUtf8();
	}
	all += secret.toUtf8();
	return QString::fromLatin1(QCryptographicHash::hash(all, QCryptographicHash::Md5).toHex());
}

LastFm::LastFm(Playback* playback, LibraryStore* library, QObject* parent)
	: QObject(parent), playback_(playback), library_(library),
	  key_(QString::fromLatin1(arietta_lastfm::kKey)), secret_(QString::fromLatin1(arietta_lastfm::kSecret)) {
	open_page_ = [](const QUrl& url) { return QDesktopServices::openUrl(url); };
	again_.setSingleShot(true);
	connect(&again_, &QTimer::timeout, this, &LastFm::pump);
	ask_session_.setInterval(3000);
	connect(&ask_session_, &QTimer::timeout, this, &LastFm::askSession);
	playing_now_.setSingleShot(true);
	playing_now_.setInterval(5000);
	connect(&playing_now_, &QTimer::timeout, this, &LastFm::sayPlayingNow);
	connect(playback_, &Playback::trackChanged, this, &LastFm::trackChanged);
	connect(playback_, &Playback::progressChanged, this, &LastFm::trackChanged);
	playback_->alsoWhenListened(this, [this](const Listened& what) { listened(what); });
	session_ = playback_->setting(QStringLiteral("lastfmSession")).toString();
	user_ = playback_->setting(QStringLiteral("lastfmUser")).toString();
	countWaiting();
	if (on()) later(3000);
}

LastFm::~LastFm() { playback_->alsoWhenListened(this, {}); }

void LastFm::setKey(const QString& key, const QString& secret) {
	key_ = key;
	secret_ = secret;
}

void LastFm::setAddresses(const QString& api, const QString& allow_page) {
	api_ = api;
	allow_page_ = allow_page;
}

void LastFm::setRetry(int first_ms) { retry_ms_ = std::max(1, first_ms); }

QNetworkReply* LastFm::call(Params params, bool with_session) {
	params[QStringLiteral("api_key")] = key_;
	if (with_session) params[QStringLiteral("sk")] = session_;
	params[QStringLiteral("api_sig")] = signature(params, secret_);
	params[QStringLiteral("format")] = QStringLiteral("json");
	// Form fields percent-encoded whole (a "+" left as it is would be read as a space).
	QByteArray body;
	for (const auto& [name, value] : params) {
		if (!body.isEmpty()) body += '&';
		body += QUrl::toPercentEncoding(name) + '=' + QUrl::toPercentEncoding(value);
	}
	QNetworkRequest r = web_request(QUrl(api_));
	r.setHeader(QNetworkRequest::ContentTypeHeader, QByteArrayLiteral("application/x-www-form-urlencoded"));
	r.setTransferTimeout(30000);
	return net_.post(r, body);
}

void LastFm::say(const QString& words, bool failed) {
	said_ = words;
	failed_ = failed;
	emit changed();
}

void LastFm::countWaiting() {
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

void LastFm::connectAccount() {
	if (!available() || asking_ || waitingForYou()) return;
	asking_ = call({{QStringLiteral("method"), QStringLiteral("auth.getToken")}}, false);
	say(tr("Asking Last.fm."), false);
	connect(asking_, &QNetworkReply::finished, this, [this, reply = asking_, body = web_read(asking_, kLongestWord)] {
		reply->deleteLater();
		if (reply != asking_) return;
		asking_ = nullptr;
		const QJsonObject answer = QJsonDocument::fromJson(body->bytes).object();
		const QString token = answer.value(QStringLiteral("token")).toString();
		static const QRegularExpression form(QStringLiteral("^[0-9A-Za-z_-]{1,100}$"));
		if (!form.match(token).hasMatch()) {
			say(tr("Last.fm could not be asked (%1). Try again later.").arg(reason_of(reply, answer)), true);
			return;
		}
		QUrl page(allow_page_);
		QUrlQuery q;
		q.addQueryItem(QStringLiteral("api_key"), key_);
		q.addQueryItem(QStringLiteral("token"), token);
		page.setQuery(q);
		if (!open_page_(page)) {
			say(tr("No browser could be opened for Last.fm's page."), true);
			return;
		}
		token_ = token;
		asked_since_ = QDateTime::currentSecsSinceEpoch();
		ask_session_.start();
		say(tr("Last.fm's page is open in your browser: allow Arietta there, and it connects by itself."), false);
	});
	emit changed();
}

void LastFm::stopWaiting() {
	if (!waitingForYou()) return;
	ask_session_.stop();
	token_.clear();
	if (asking_) {
		QNetworkReply* reply = asking_;
		asking_ = nullptr;
		reply->abort();
	}
	// (Asked to connect again since the session is no longer taken, that is still so.)
	if (connectAgain()) say(refusedWords(), true);
	else say(tr("Not connected: nothing is sent."), false);
}

void LastFm::askSession() {
	if (!waitingForYou() || asking_) return;
	if (QDateTime::currentSecsSinceEpoch() - asked_since_ > kAskSessionFor) {
		ask_session_.stop();
		token_.clear();
		say(tr("Arietta was not allowed on Last.fm's page in time. Connect again to try once more."), true);
		return;
	}
	asking_ = call({{QStringLiteral("method"), QStringLiteral("auth.getSession")}, {QStringLiteral("token"), token_}}, false);
	connect(asking_, &QNetworkReply::finished, this, [this, reply = asking_, body = web_read(asking_, kLongestWord)] {
		reply->deleteLater();
		if (reply != asking_) return;
		asking_ = nullptr;
		const QJsonObject answer = QJsonDocument::fromJson(body->bytes).object();
		const QJsonObject s = answer.value(QStringLiteral("session")).toObject();
		const QString key = s.value(QStringLiteral("key")).toString();
		if (!key.isEmpty() && key.size() <= 200) {
			ask_session_.stop();
			token_.clear();
			// In place of a session that is no longer taken: what waits is this account's only where it
			// is the same one's (names there are one whatever their capitals).
			const QString user = s.value(QStringLiteral("name")).toString().left(100);
			const bool same_account = !on() || session_ == key || (!user.isEmpty() && user.compare(user_, Qt::CaseInsensitive) == 0);
			const int dropped = same_account ? 0 : letGoOfWhatWaits();
			session_ = key;
			user_ = user;
			refused_ = session_refused_ = false;
			failures_ = 0;
			said_key_.clear();
			playback_->setSetting(QStringLiteral("lastfmSession"), session_);
			playback_->setSetting(QStringLiteral("lastfmUser"), user_);
			QString words = user_.isEmpty() ? tr("Connected.") : tr("Connected as %1.").arg(user_);
			if (dropped > 0) words += QLatin1Char(' ') + tr("The %n scrobble(s) that waited for the account before will not be sent.", "", dropped);
			say(words, false);
			pump();
			return;
		}
		const int error = error_of(answer);
		if (error == kNotAllowedYet || error == 0) return;   // not yet (or not reached): asked again
		ask_session_.stop();
		token_.clear();
		say(error == kTokenExpired ? tr("Arietta was not allowed on Last.fm's page in time. Connect again to try once more.")
		                           : tr("Last.fm did not connect (%1).").arg(reason_of(reply, answer)), true);
	});
}

void LastFm::forget() {
	stopWaiting();
	if (asking_) {                       // for the token: Last.fm's page is not opened any more
		QNetworkReply* reply = asking_;
		asking_ = nullptr;
		reply->abort();
	}
	if (sending_) {
		QNetworkReply* reply = sending_;
		sending_ = nullptr;
		reply->abort();
	}
	again_.stop();
	playing_now_.stop();
	session_.clear();
	user_.clear();
	refused_ = session_refused_ = false;
	failures_ = 0;
	singles_ = 0;
	said_key_.clear();
	pending_key_.clear();
	playback_->setSetting(QStringLiteral("lastfmSession"), QString());
	playback_->setSetting(QStringLiteral("lastfmUser"), QString());
	const int dropped = letGoOfWhatWaits();
	say(dropped > 0 ? tr("Not connected. The %n scrobble(s) that were waiting will not be sent.", "", dropped) : tr("Not connected: nothing is sent."), false);
}

void LastFm::listened(const Listened& what) {
	// Last.fm's rule: longer than 30 seconds, and heard half through or for four minutes (`counted`).
	if (!on() || !available() || !what.counted || what.duration <= 30 || arietta::is_stream_url(what.path)) return;
	const QString title = text(what.title).trimmed(), artist = text(what.artist).trimmed();
	if (title.isEmpty() || artist.isEmpty()) return;
	const qint64 at = QDateTime::currentSecsSinceEpoch() - (qint64)what.seconds;
	QJsonObject s{{"artist", artist.left(1000)}, {"track", title.left(1000)}, {"timestamp", at}, {"duration", (qint64)(what.duration + 0.5)}};
	if (!text(what.album).trimmed().isEmpty()) s["album"] = text(what.album).trimmed().left(1000);
	Library::TrackIds ids;
	bool known = false;
	if (what.library_track > 0) {
		try {
			known = library_->own().track_ids(what.library_track, ids);
		} catch (const std::exception&) {
		}
	}
	if (known) {
		static const QRegularExpression uuid(QStringLiteral("^[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}$"));
		const QString album_artist = text(ids.album_artist).trimmed();
		if (!album_artist.isEmpty() && album_artist != artist) s["albumArtist"] = album_artist.left(1000);
		if (ids.track > 0) s["trackNumber"] = ids.track;
		const QString mbid = text(ids.recording).trimmed().toLower();
		if (uuid.match(mbid).hasMatch()) s["mbid"] = mbid;
	}
	try {
		library_->own().post_later(kService, at, QJsonDocument(s).toJson(QJsonDocument::Compact).toStdString());
	} catch (const std::exception&) {
		return;
	}
	countWaiting();
	pump();
}

void LastFm::later_today() { again_.start((int)std::min<qint64>((qint64)retry_ms_ * 180, 6 * 3600 * 1000)); }      // three hours

void LastFm::later(int ms) { again_.start(std::clamp(ms, 0, kLongestWait)); }

bool LastFm::noteSent(const std::vector<int64_t>& ids) {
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
int LastFm::letGoOfWhatWaits() {
	const int dropped = waiting_;
	left_out_ = 0;
	playback_->setSetting(QStringLiteral("lastfmForgetUntil"), (qint64)QDateTime::currentSecsSinceEpoch());
	forgetWhatWaited();
	countWaiting();
	return dropped;
}

bool LastFm::forgetWhatWaited() {
	const QVariant until = playback_->setting(QStringLiteral("lastfmForgetUntil"));
	if (!until.isValid() || until.isNull()) return true;
	try {
		library_->own().forget_outgoing(kService, until.toLongLong());
	} catch (const std::exception&) {
		return false;
	}
	playback_->setSetting(QStringLiteral("lastfmForgetUntil"), QVariant());
	countWaiting();
	return true;
}

void LastFm::pump() {
	if (!on() || !available() || refused_ || sending_ || again_.isActive()) return;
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
	Params params{{QStringLiteral("method"), QStringLiteral("track.scrobble")}};
	std::vector<int64_t> ids, unreadable;
	for (const Library::Outgoing& o : batch) {
		const QJsonObject s = QJsonDocument::fromJson(QByteArray::fromStdString(o.body)).object();
		if (s.value(QStringLiteral("artist")).toString().isEmpty() || s.value(QStringLiteral("track")).toString().isEmpty()) {
			unreadable.push_back(o.id);
			continue;
		}
		const QString n = QStringLiteral("[%1]").arg(ids.size());
		for (auto it = s.begin(); it != s.end(); ++it) {
			const QString value = it.value().isString() ? it.value().toString() : QString::number(it.value().toInteger());
			params[it.key() + n] = value;
		}
		ids.push_back(o.id);
	}
	if (!unreadable.empty()) {
		if (!noteSent(unreadable)) return;
		countWaiting();
	}
	if (ids.empty()) {
		pump();
		return;
	}
	sending_ = call(std::move(params), true);
	connect(sending_, &QNetworkReply::finished, this, [this, reply = sending_, body = web_read(sending_, kLongestWord), ids] { tookBatch(reply, *body, ids); });
}

void LastFm::tookBatch(QNetworkReply* reply, const WebBody& body, const std::vector<int64_t>& ids) {
	reply->deleteLater();
	if (reply != sending_) return;
	sending_ = nullptr;
	const QJsonObject answer = QJsonDocument::fromJson(body.bytes).object();
	const int error = error_of(answer);
	// What became of each: a list as long as what was sent, or the one by itself. Where that is not there only a count of
	// them all as taken tells; anything else tells nothing of any, and none is counted as sent.
	const QJsonObject word = answer.value(QStringLiteral("scrobbles")).toObject(), counts = word.value(QStringLiteral("@attr")).toObject();
	const QJsonValue each = word.value(QStringLiteral("scrobble"));
	const QJsonArray said = each.isArray() ? each.toArray() : each.isObject() ? QJsonArray{each} : QJsonArray{};
	// (A number as it writes them, "0" or 0; -1 for anything else, and for nothing at all.)
	const auto number = [](const QJsonValue& v) {
		bool read = v.isDouble();
		const qint64 n = v.isString() ? v.toString().toLongLong(&read) : v.toInteger(-1);
		return read && n >= 0 ? n : qint64(-1);
	};
	const qint64 taken = number(counts.value(QStringLiteral("accepted"))), passed = number(counts.value(QStringLiteral("ignored")));
	// Why it ignored a listen, 0 where it took it, -1 where it does not say. Every one has to be said, and as its count says.
	std::vector<qint64> codes;
	for (const QJsonValue& one : said) codes.push_back(number(one.toObject().value(QStringLiteral("ignoredMessage")).toObject().value(QStringLiteral("code"))));
	const qint64 zeros = std::count(codes.begin(), codes.end(), 0);
	const bool told = codes.size() == ids.size() && std::count(codes.begin(), codes.end(), -1) == 0 && (counts.isEmpty() || (taken == zeros && passed == (qint64)codes.size() - zeros));
	const bool all_taken = each.isUndefined() && taken == (qint64)ids.size() && passed == 0;
	if (error == 0 && !told && !all_taken && answer.contains(QStringLiteral("scrobbles")) && ids.size() > 1) {
		// One by one, so that each answer is about one. (Those it did take it knows by their times.)
		singles_ = ids.size();
		pump();
		return;
	}
	if (error == 0 && (told || all_taken)) {
		// Taken, or ignored: for good what is too old or not known to it, for today what is beyond a day's
		// number of them.
		failures_ = 0;
		if (singles_ > 0) --singles_;
		std::vector<int64_t> done;
		for (size_t i = 0; i < ids.size(); ++i) {
			const qint64 ignored = told ? codes[i] : 0;
			if (ignored == kDailyLimit) continue;
			if (ignored != 0) ++left_out_;
			done.push_back(ids[i]);
		}
		if (!done.empty() && !noteSent(done)) return;
		countWaiting();
		const bool enough = done.size() < ids.size();
		QString words = enough          ? tr("Last.fm takes no more scrobbles today: %n wait(s) and will be sent later.", "", waiting_)
		                : waiting_ == 0 ? tr("Everything heard is scrobbled.")
		                                : tr("Sending: %n scrobble(s) still wait.", "", waiting_);
		if (left_out_ > 0) words += QLatin1Char(' ') + tr("Last.fm did not take %n scrobble(s): heard more than two weeks before, or without a name it knows.", "", left_out_);
		say(words, enough || left_out_ > 0);
		if (enough) {
			later_today();
			return;
		}
		pump();
		return;
	}
	if (error == kInvalidParameters) {
		if (ids.size() > 1) {
			singles_ = ids.size();
		} else {
			if (singles_ > 0) --singles_;
			if (!noteSent(ids)) return;
			countWaiting();
			say(tr("Last.fm refused one scrobble (%1); it is left out.").arg(reason_of(reply, answer)), true);
		}
		pump();
		return;
	}
	if (error == kInvalidSession) {
		refused_ = session_refused_ = true;
		say(refusedWords(), true);
		return;
	}
	if (error == kInvalidKey || error == kKeySuspended || error == kInvalidSignature) {
		refused_ = true;
		say(tr("Last.fm refuses this build of Arietta (%1), so nothing is sent. A newer Arietta may help.").arg(reason_of(reply, answer)) + QLatin1Char(' ') + tr("%n scrobble(s) wait.", "", waiting_), true);
		return;
	}
	// Offline, busy, a limit, or not reached: again later, waiting longer each time.
	++failures_;
	int wait = (int)std::min<qint64>((qint64)retry_ms_ << std::min(failures_ - 1, 20), kLongestWait);
	if (error == kRateLimit) wait = std::max(wait, 5 * 60 * 1000);
	say(tr("%n scrobble(s) wait: Last.fm cannot be reached (%1). Trying again in %2.", "", waiting_).arg(reason_of(reply, answer)).arg(minutes(wait)), true);
	later(wait);
}

QString LastFm::refusedWords() const {
	return tr("Last.fm no longer takes Arietta's connection, so nothing is sent: connect again.") + QLatin1Char(' ') + tr("%n scrobble(s) wait.", "", waiting_);
}

QString LastFm::nowKey() const {
	if (!playback_->playing() || playback_->paused() || playback_->live()) return {};
	return playback_->title() + QLatin1Char('\n') + playback_->artist() + QLatin1Char('\n') + playback_->albumTitle();
}

void LastFm::trackChanged() {
	if (!on() || !available()) return;
	const QString key = nowKey();
	if (key.isEmpty()) {
		playing_now_.stop();
		pending_key_.clear();
		return;
	}
	if (key == said_key_ || key == pending_key_) return;
	pending_key_ = key;
	playing_now_.start();
}

void LastFm::sayPlayingNow() {
	const QString key = nowKey();
	if (!on() || refused_ || key.isEmpty() || key != pending_key_) return;
	said_key_ = key;
	pending_key_.clear();
	const QString title = playback_->title().trimmed(), artist = playback_->artist().trimmed();
	if (title.isEmpty() || artist.isEmpty()) return;
	Params params{{QStringLiteral("method"), QStringLiteral("track.updateNowPlaying")},
	              {QStringLiteral("artist"), artist.left(1000)},
	              {QStringLiteral("track"), title.left(1000)}};
	const QString album = playback_->albumTitle().trimmed();
	if (!album.isEmpty()) params[QStringLiteral("album")] = album.left(1000);
	if (playback_->duration() > 0) params[QStringLiteral("duration")] = QString::number((qint64)(playback_->duration() + 0.5));
	// Nothing is done with the answer: "now playing" is worth nothing later.
	QNetworkReply* reply = call(std::move(params), true);
	web_read(reply, kLongestWord);
	connect(reply, &QNetworkReply::finished, reply, &QObject::deleteLater);
}
