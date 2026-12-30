// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/lookup_client.h"
#include "app/web_agent.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QTimer>
#include <QUrlQuery>

#include <algorithm>
#include <memory>
#include <numeric>

#include "app/library_store.h"

using namespace arietta;

namespace {

constexpr int kMostEditions = 12;              // shown to choose from
constexpr int kLookedAt = 5;                   // of them, how many are asked for their tracks, at most, before one is settled on
constexpr int kFitsExactly = 95;               // a fit that needs no further looking: as many tracks, each as long to within three seconds
constexpr int kTries = 5;                      // of a question the catalogue is too busy for
constexpr qint64 kLargestAnswer = 24 << 20;    // a picture can be large; nothing here is larger

QString text(const std::string& s) { return QString::fromStdString(s); }
std::string str(const QJsonValue& v) { return v.toString().toStdString(); }

// Who something is by, from the catalogue's list of names and the words between them.
std::string credit(const QJsonValue& credits) {
	QString out;
	for (const QJsonValue& v : credits.toArray()) {
		const QJsonObject o = v.toObject();
		out += o.value("name").toString() + o.value("joinphrase").toString();
	}
	return out.trimmed().toStdString();
}

// The same as names, one by one: "Some Band; A Singer" for "Some Band & A Singer".
std::string credit_names(const QJsonValue& credits) {
	QStringList names;
	for (const QJsonValue& v : credits.toArray()) {
		const QString name = v.toObject().value("name").toString().trimmed();
		if (!name.isEmpty() && !names.contains(name)) names.push_back(name);
	}
	return names.join(QStringLiteral("; ")).toStdString();
}

// Where in the world an edition was sold, for the codes that are not a country's.
QString place(const std::string& code) {
	if (code == "XE") return Lookup::tr("Europe");
	if (code == "XW") return Lookup::tr("worldwide");
	return text(code);
}

// What comes back from the catalogue says it is from Arietta. The catalogue asks for an
// address to write to besides; the project has none until it is published.

}  // namespace

LookupRelease release_from(const QJsonObject& e) {
	LookupRelease r;
	r.id = str(e.value("id"));
	r.title = str(e.value("title"));
	r.artist = credit(e.value("artist-credit"));
	r.artist_names = credit_names(e.value("artist-credit"));
	r.date = str(e.value("date"));
	r.country = str(e.value("country"));
	r.status = str(e.value("status"));
	r.catalogue_score = e.value("score").toVariant().toInt();
	const QJsonObject group = e.value("release-group").toObject();
	r.group = str(group.value("id"));
	r.first_date = str(group.value("first-release-date"));
	const QJsonArray labels = e.value("label-info").toArray();
	if (!labels.isEmpty()) {
		r.label = str(labels[0].toObject().value("label").toObject().value("name"));
		r.catalog_number = str(labels[0].toObject().value("catalog-number"));
	}
	QStringList formats;
	int listed = 0;
	for (const QJsonValue& m : e.value("media").toArray()) {
		const QJsonObject medium = m.toObject();
		++r.discs;
		formats.push_back(medium.value("format").toString());
		listed += medium.value("track-count").toInt();
		const int disc = medium.value("position").toInt(r.discs);
		LookupRelease::Disc known{disc, {}};
		for (const QJsonValue& d : medium.value("discs").toArray())
			if (const std::string id = str(d.toObject().value("id")); !id.empty()) known.disc_ids.push_back(id);
		if (!known.disc_ids.empty()) r.disc_ids.push_back(std::move(known));
		int place_on_disc = 0;
		for (const QJsonValue& t : medium.value("tracks").toArray()) {
			const QJsonObject track = t.toObject();
			LookupTrack one;
			one.disc = disc;
			one.number = track.value("position").toInt(++place_on_disc);
			one.title = str(track.value("title"));
			if (one.title.empty()) one.title = str(track.value("recording").toObject().value("title"));
			one.artist = credit_names(track.value("artist-credit"));
			if (one.artist.empty()) one.artist = r.artist_names;
			double ms = track.value("length").toDouble();
			if (ms <= 0) ms = track.value("recording").toObject().value("length").toDouble();
			one.seconds = ms > 0 && ms < 1e9 ? ms / 1000.0 : 0;
			r.tracklist.push_back(std::move(one));
		}
	}
	r.tracks = e.value("track-count").toInt(listed);
	formats.removeAll(QString());
	if (!formats.isEmpty()) {
		const bool same = std::all_of(formats.begin(), formats.end(), [&](const QString& f) { return f == formats[0]; });
		r.format = (same ? (formats.size() > 1 ? QStringLiteral("%1 × %2").arg(formats.size()).arg(formats[0]) : formats[0]) : formats.join(QStringLiteral(" + "))).toStdString();
	}
	// What most agree on first. An edition's own, or else the album's whatever the edition.
	QJsonArray genres = e.value("genres").toArray();
	if (genres.isEmpty()) genres = group.value("genres").toArray();
	std::vector<std::pair<int, std::string>> voted;
	for (const QJsonValue& g : genres) voted.emplace_back(g.toObject().value("count").toInt(), str(g.toObject().value("name")));
	std::stable_sort(voted.begin(), voted.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
	for (const auto& [count, name] : voted)
		if (!name.empty()) r.genres.push_back(name);
	r.has_front = e.value("cover-art-archive").toObject().value("front").toBool();
	return r;
}

Lookup::Lookup(LibraryStore* library, const QString& kept, QObject* parent)
	: QObject(parent), library_(library), kept_(kept), catalogue_(QStringLiteral("https://musicbrainz.org/ws/2")), covers_(QStringLiteral("https://coverartarchive.org")) {
	// The pictures fetched to be shown are passing files: one a CD keeps, or the listener keeps
	// for an album, is copied elsewhere. Those of a day ago go (each CD put in and each edition
	// looked at left one, up to 24 MiB, for ever); a newer one may be on the screen of another
	// Arietta, or of the other lookup that shares the folder.
	if (kept_.isEmpty()) return;
	const QDateTime day_ago = QDateTime::currentDateTimeUtc().addDays(-1);
	for (const QFileInfo& f : QDir(kept_).entryInfoList({QStringLiteral("looked-up-*.jpg"), QStringLiteral("looked-up-*.png")}, QDir::Files))
		if (f.lastModified().toUTC() < day_ago) QFile::remove(f.filePath());
}

Lookup::~Lookup() = default;

void Lookup::setAddresses(const QString& catalogue, const QString& covers) {
	catalogue_ = catalogue;
	covers_ = covers;
}

void Lookup::setPause(int ms) { pause_ms_ = std::max(0, ms); }

// The catalogue's rule is per program, not per page that asks: every lookup takes its turn on one clock.
namespace {
QElapsedTimer& shared_clock() {
	static QElapsedTimer clock = [] {
		QElapsedTimer c;
		c.start();
		return c;
	}();
	return clock;
}
qint64 shared_next_turn = 0;

QString catalogue_error(int status) {
	if (status == 502 || status == 504) return Lookup::tr("MusicBrainz is temporarily unavailable (HTTP %1). Please try again later.").arg(status);
	if (status == 503) return Lookup::tr("MusicBrainz is too busy to answer just now. Try again in a minute.");
	return Lookup::tr("MusicBrainz did not answer the question (it said %1).").arg(status);
}
}  // namespace

// (In seconds, ten minutes at most: times a thousand in an int it overflowed above 2,147,483 s, came
// out negative, and the catalogue was asked again at once. A date, which the header may also be,
// is the usual pause.)
qint64 Lookup::retry_after_ms(const QByteArray& named, int pause_ms, int tries) {
	bool number = false;
	const qlonglong seconds = named.trimmed().toLongLong(&number);
	const qint64 ms = number ? std::clamp<qint64>(seconds, 0, 600) * 1000 : 0;
	return std::max<qint64>(ms, pause_ms) * (tries + 1);
}

void Lookup::fail(const QString& what) {
	said_ = what;
	failed_ = true;
	emit changed();
}

void Lookup::clear() {
	++generation_;
	found_.clear();
	fits_.clear();
	chosen_.clear();
	chosen_id_.clear();
	said_.clear();
	failed_ = false;
	picture_coming_ = false;
	emit changed();
}

// One question, in its turn: not sooner after the one before than the catalogue allows, and
// again after a while if the catalogue says it is busy. `answered` gets the status the server
// gave and what it sent; a server that could not be reached at all is said here.
void Lookup::ask(const QUrl& url, std::function<void(int, const QByteArray&)> answered, int tries, bool needed) {
	if (tries == 0) {
		++waiting_;
		emit changed();
	}
	const quint64 generation = generation_;
	// Its turn: behind every question that waits already, the catalogue's pause after each.
	const qint64 now = shared_clock().elapsed();
	const qint64 turn = std::max(now, shared_next_turn);
	shared_next_turn = turn + pause_ms_;
	QTimer::singleShot((int)(turn - now), this, [this, url, answered, tries, generation, needed] {
		if (generation != generation_) {
			--waiting_;
			emit changed();
			return;
		}
		QNetworkRequest request = web_request(url);
		request.setTransferTimeout(needed ? 20000 : 45000);         // a large picture from a slow archive takes its time
		QNetworkReply* reply = net_.get(request);
		// The answer is read as it comes, and let go of once it is larger than any taken here (or at
		// once, where it says it will be): held to the end, a server that sent gigabytes, or without
		// end, had it all in memory. Qt reads on a thread of its own, faster than this one hears of
		// it, so its own buffer is small: it stops reading while that is full.
		reply->setReadBufferSize(1 << 20);
		auto body = std::make_shared<QByteArray>();
		const auto take = [reply, body] {
			if (reply->property("tooLarge").toBool()) return;
			const qint64 told = reply->header(QNetworkRequest::ContentLengthHeader).toLongLong();
			if (told <= kLargestAnswer) body->append(reply->readAll());
			if (told > kLargestAnswer || body->size() > kLargestAnswer) {
				reply->setProperty("tooLarge", true);
				body->clear();
				reply->abort();
			}
		};
		connect(reply, &QNetworkReply::readyRead, this, take);
		connect(reply, &QNetworkReply::finished, this, [this, reply, url, answered, tries, generation, needed, body, take] {
			take();
			reply->deleteLater();
			const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
			if (generation != generation_) {
				--waiting_;
				emit changed();
				return;
			}
			if ((status == 503 || (needed && (status == 502 || status == 504))) && tries + 1 < kTries && !reply->property("tooLarge").toBool()) {
				// Busy: again after the time it names (a second, as a rule), and a little longer each time.
				// Not if another lookup has begun meanwhile: the answer would belong to that one.
				QTimer::singleShot((int)retry_after_ms(reply->rawHeader("Retry-After"), pause_ms_, tries), this, [this, url, answered, tries, needed, generation] {
					if (generation != generation_) {
						--waiting_;
						emit changed();
						return;
					}
					ask(url, answered, tries + 1, needed);
				});
				return;
			}
			--waiting_;
			if (reply->property("tooLarge").toBool()) {
				answered(status ? status : 200, {});
				emit changed();
				return;
			}
			const bool unheard = status == 0 || web_broke_off(reply);      // half an answer is none
			if (unheard && !needed) {
				answered(0, {});
				emit changed();
				return;
			}
			if (unheard) {
				fail(Lookup::tr("The catalogue could not be reached (%1). Is this computer on the internet?").arg(reply->errorString()));
				return;
			}
			answered(status, *body);
			emit changed();
		});
	});
}

// How an edition fits the listener's album, in the window's language.
QString Lookup::fit_words(const LookupFit& fit, bool this_disc) {
	if (this_disc) return tr("this very disc, by its table of contents");
	QStringList said;
	if (fit.listed > 0 && fit.have > 0)
		said << (fit.listed == fit.have ? tr("%n track(s), as yours", "", fit.listed) : tr("%n track(s) (yours has %1)", "", fit.listed).arg(fit.have));
	if (fit.seconds > 0) said << (fit.close ? tr("lengths within %n second(s)", "", fit.seconds) : tr("lengths differ by up to %n second(s)", "", fit.seconds));
	return said.join(QStringLiteral("; "));
}

QVariantList Lookup::editions() const {
	QVariantList out;
	for (size_t i = 0; i < found_.size(); ++i) {
		const LookupRelease& r = found_[i];
		QStringList line;
		if (r.date.size() >= 4) line.push_back(text(r.date.substr(0, 4)));
		if (!r.country.empty()) line.push_back(place(r.country));
		if (!r.format.empty()) line.push_back(text(r.format));
		if (r.disc > 0 && r.discs > 1) line.push_back(Lookup::tr("disc %1 of %2").arg(r.disc).arg(r.discs));
		if (!r.label.empty()) line.push_back(text(r.label));
		if (!r.status.empty() && r.status != "Official") line.push_back(text(r.status).toLower());
		out.push_back(QVariantMap{{"id", text(r.id)}, {"title", text(r.title)}, {"artist", text(r.artist)}, {"line", line.join(QStringLiteral("  ·  "))}, {"fit", fits_[i].score},
		                          {"words", fit_words(fits_[i], r.exact_disc)}, {"chosen", text(r.id) == chosen_id_}, {"thisDisc", r.exact_disc}});
	}
	return out;
}

void Lookup::find(qint64 album, const QString& title, const QString& artist) {
	clear();
	track_ids_.clear();
	mine_ = library_->lookupAlbum(album, &track_ids_, missing_only_);
	if (missing_only_ && (mine_.tracks.empty() || mine_.title.empty() || mine_.artist.empty())) return;
	if (mine_.tracks.empty()) {
		fail(Lookup::tr("There is no such album in the library."));
		return;
	}
	if (!title.trimmed().isEmpty()) mine_.title = title.trimmed().toStdString();
	if (!artist.trimmed().isEmpty()) mine_.artist = artist.trimmed().toStdString();
	if (mine_.title.empty()) {
		fail(Lookup::tr("The album has no title to ask by. Type one above, then look it up."));
		return;
	}
	said_ = Lookup::tr("Asking MusicBrainz for “%1”").arg(text(mine_.title));
	QUrl url(catalogue_ + QStringLiteral("/release/"));
	QUrlQuery query;
	query.addQueryItem(QStringLiteral("query"), QString::fromLatin1(QUrl::toPercentEncoding(text(lookup_question(mine_.title, mine_.artist)))));
	query.addQueryItem(QStringLiteral("fmt"), QStringLiteral("json"));
	query.addQueryItem(QStringLiteral("limit"), QStringLiteral("25"));
	url.setQuery(query);
	ask(url, [this](int status, const QByteArray& body) {
		const QJsonObject answer = QJsonDocument::fromJson(body).object();
		if (status != 200 || !answer.contains("releases")) {
			fail(catalogue_error(status));
			return;
		}
		std::vector<LookupRelease> all;
		for (const QJsonValue& v : answer.value("releases").toArray()) {
			LookupRelease r = release_from(v.toObject());
			if (!r.id.empty()) all.push_back(std::move(r));
		}
		// The ones that fit best, best first.
		std::vector<LookupFit> fits;
		for (const LookupRelease& r : all) fits.push_back(lookup_fit(mine_, r));
		std::vector<size_t> order(all.size());
		std::iota(order.begin(), order.end(), 0);
		std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) { return fits[a].score > fits[b].score; });
		for (size_t i = 0; i < order.size() && (int)i < kMostEditions; ++i) {
			found_.push_back(all[order[i]]);
			fits_.push_back(fits[order[i]]);
		}
		if (found_.empty()) {
			said_ = Lookup::tr("MusicBrainz knows no album of that title by that artist. Other words for it, typed above, may find it.");
			return;
		}
		// Which of them the listener has is told by the lengths of its tracks: the likeliest few
		// are asked for theirs, one after the other, before one is settled on.
		lookAtNext(0, std::min<int>(kLookedAt, (int)found_.size()));
	});
}

void Lookup::findDisc(const QString& discId, const QString& toc, const LookupAlbum& disc, bool take) {
	clear();
	mine_ = disc;
	track_ids_.clear();
	for (size_t i = 0; i < disc.tracks.size(); ++i) track_ids_.push_back((qint64)i);
	said_ = Lookup::tr("Asking MusicBrainz about the disc");
	// By the disc's own name; where that is not known, by its table of contents (discs of the same
	// edition pressed elsewhere have their tracks a few sectors apart).
	QUrl url(catalogue_ + QStringLiteral("/discid/") + discId);
	QUrlQuery query;
	query.addQueryItem(QStringLiteral("toc"), QString(toc).replace(QLatin1Char(' '), QLatin1Char('+')));
	query.addQueryItem(QStringLiteral("cdstubs"), QStringLiteral("no"));
	query.addQueryItem(QStringLiteral("inc"), QStringLiteral("artists+recordings+artist-credits+release-groups+labels"));
	query.addQueryItem(QStringLiteral("fmt"), QStringLiteral("json"));
	url.setQuery(query);
	const std::string id = discId.toStdString();
	ask(url, [this, id, take](int status, const QByteArray& body) {
		const QJsonObject answer = QJsonDocument::fromJson(body).object();
		if (status == 404 || (status == 200 && answer.value("releases").toArray().isEmpty())) {
			said_ = Lookup::tr("MusicBrainz does not know this disc.");
			return;
		}
		if (status != 200) {
			fail(catalogue_error(status));
			return;
		}
		std::vector<std::pair<LookupRelease, LookupFit>> all;
		for (const QJsonValue& v : answer.value("releases").toArray()) {
			LookupRelease r = one_disc(release_from(v.toObject()), id, mine_);
			if (r.id.empty() || r.tracklist.empty()) continue;
			LookupFit fit = lookup_fit(mine_, r);
			if (r.exact_disc) {
				fit.score = std::max(fit.score, 99);
			}
			all.emplace_back(std::move(r), std::move(fit));
		}
		std::stable_sort(all.begin(), all.end(), [](const auto& a, const auto& b) { return a.second.score > b.second.score; });
		for (size_t i = 0; i < all.size() && (int)i < kMostEditions; ++i) {
			found_.push_back(std::move(all[i].first));
			fits_.push_back(std::move(all[i].second));
		}
		if (found_.empty()) {
			said_ = Lookup::tr("MusicBrainz does not know this disc.");
			return;
		}
		if (!found_[0].exact_disc) {
			// MusicBrainz does not know this disc: what it answered with are albums that merely have
			// as many tracks of about the same lengths (on a real disc, eight songs of four minutes
			// brought albums of another country). None of them is taken by itself.
			said_ = tr("MusicBrainz does not know this disc. It has %n album(s) with as many tracks of about the same lengths: if one of them is this disc, choose it.", "", (int)found_.size());
			return;
		}
		said_ = found_.size() == 1 ? tr("Found on MusicBrainz.") : tr("Found on MusicBrainz: %n edition(s) with this disc, the likeliest first.", "", (int)found_.size());
		if (take) choose(text(found_[0].id));
		else said_ = tr("Found on MusicBrainz: %n edition(s) with this disc. Choose the one this is, or none.", "", (int)found_.size());
	});
}

// The next of the likeliest editions is asked for its tracks; with one that fits exactly, or
// the last of them, the looking ends.
void Lookup::lookAtNext(int index, int of) {
	said_ = found_.size() == 1 ? tr("One edition found; looking at its tracks")
	                           : tr("%n edition(s) found; looking at the tracks of the likeliest (%1 of up to %2)", "", (int)found_.size()).arg(index + 1).arg(of);
	const QString id = text(found_[(size_t)index].id);
	lookAt(id, [this, id, index, of](bool) {
		const auto at = std::find_if(found_.begin(), found_.end(), [&](const LookupRelease& r) { return text(r.id) == id; });
		const bool exact = at != found_.end() && fits_[(size_t)(at - found_.begin())].score >= kFitsExactly;
		if (exact || index + 1 >= of) settle();
		else lookAtNext(index + 1, of);
	});
}

// Some editions are known by their tracks now. The best of those is settled on: one that was
// not looked at is only a title and a number of tracks, however well those fit. In the list
// the ones that were looked at come first.
void Lookup::settle() {
	std::vector<size_t> order(found_.size());
	std::iota(order.begin(), order.end(), 0);
	std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) {
		const bool known_a = !found_[a].tracklist.empty(), known_b = !found_[b].tracklist.empty();
		return known_a != known_b ? known_a : fits_[a].score > fits_[b].score;
	});
	std::vector<LookupRelease> found;
	std::vector<LookupFit> fits;
	for (const size_t i : order) {
		found.push_back(std::move(found_[i]));
		fits.push_back(std::move(fits_[i]));
	}
	found_ = std::move(found);
	fits_ = std::move(fits);
	said_ = found_.size() == 1 ? tr("One edition found.") : tr("%n edition(s) found, the one that fits yours best first.", "", (int)found_.size());
	choose(text(found_[0].id));
}

// An edition's tracks asked for. `then` hears whether they are known now; an edition that
// cannot be asked about stays as the search listed it.
void Lookup::lookAt(const QString& id, std::function<void(bool)> then) {
	QUrl url(catalogue_ + QStringLiteral("/release/") + id);
	url.setQuery(QStringLiteral("inc=recordings+artist-credits+release-groups+labels+genres&fmt=json"));
	ask(url, [this, id, then](int status, const QByteArray& body) {
		const QJsonObject answer = QJsonDocument::fromJson(body).object();
		const auto at = std::find_if(found_.begin(), found_.end(), [&](const LookupRelease& r) { return text(r.id) == id; });
		if (at == found_.end()) return;
		const bool known = status == 200 && answer.value("id").toString() == id;
		if (known) {
			LookupRelease whole = release_from(answer);
			whole.catalogue_score = at->catalogue_score;
			const size_t i = (size_t)(at - found_.begin());
			found_[i] = std::move(whole);
			fits_[i] = lookup_fit(mine_, found_[i]);
		}
		then(known);
	});
}

// What the edition says the album is, for the page; and its picture is sent for.
void Lookup::show(size_t index) {
	const LookupRelease& r = found_[index];
	// A batch has no listener reviewing the match. Require the same artist, title,
	// track count and a close timing match before asking the archive for a picture.
	if (missing_only_ && (fits_[index].score < kFitsExactly || names_alike(mine_.title, r.title) < 1 ||
	                      names_alike(mine_.artist, r.artist) < 1 || r.tracklist.size() != mine_.tracks.size())) return;
	const LookupNames names = lookup_names(mine_, r);
	QVariantList tracks;
	for (size_t t = 0; t < names.tracks.size() && t < track_ids_.size(); ++t)
		tracks.push_back(QVariantMap{{"trackId", track_ids_[t]}, {"found", names.tracks[t].found}, {"number", names.tracks[t].number}, {"title", text(names.tracks[t].title)},
		                             {"artist", text(names.tracks[t].artist)}});
	chosen_ = {{"id", text(r.id)}, {"title", text(names.title)}, {"artist", text(names.artist)}, {"year", text(names.year)}, {"genre", text(names.genre)}, {"tracks", tracks}, {"picture", QString()},
	           {"disc", r.disc}, {"discs", r.discs}};   // which of the edition's discs the listener's is (0: not known), and how many it has
	// The edition's own picture where the catalogue says it has one; the album's in any case.
	fetchPicture(text(r.id), r.has_front, text(r.group));
}

void Lookup::choose(const QString& id) {
	const auto at = std::find_if(found_.begin(), found_.end(), [&](const LookupRelease& r) { return text(r.id) == id; });
	if (at == found_.end()) return;
	chosen_id_ = id;
	chosen_.clear();
	picture_coming_ = false;
	failed_ = false;
	if (!at->tracklist.empty()) {
		show((size_t)(at - found_.begin()));
		emit changed();
		return;
	}
	// One whose tracks were not asked for yet (or could not be).
	lookAt(id, [this, id](bool known) {
		if (id != chosen_id_) return;
		const auto now = std::find_if(found_.begin(), found_.end(), [&](const LookupRelease& r) { return text(r.id) == id; });
		if (!known || now == found_.end()) {
			fail(Lookup::tr("MusicBrainz did not say what is on that edition."));
			return;
		}
		show((size_t)(now - found_.begin()));
	});
	emit changed();
}

// The front cover of an edition. Where it is looked for, in turn: the edition's own picture
// at a size worth keeping, the same as it was uploaded (older ones have no copy at that
// size), and the picture of the album whatever the edition (`group`). A place that has none,
// or does not answer, is passed over: an album without a picture is no fault of the lookup.
void Lookup::fetchPicture(const QString& id, bool own, const QString& group) {
	picture_coming_ = true;
	QStringList places;
	if (own) places << covers_ + QStringLiteral("/release/") + id + QStringLiteral("/front-1200") << covers_ + QStringLiteral("/release/") + id + QStringLiteral("/front");
	if (!group.isEmpty()) places << covers_ + QStringLiteral("/release-group/") + group + QStringLiteral("/front-1200") << covers_ + QStringLiteral("/release-group/") + group + QStringLiteral("/front");
	tryPicture(id, places);
}

void Lookup::tryPicture(const QString& id, QStringList places) {
	if (places.isEmpty()) {
		picture_coming_ = false;
		emit changed();
		return;
	}
	const QString place = places.takeFirst();
	ask(QUrl(place), [this, id, places](int status, const QByteArray& body) {
		if (id != chosen_id_) return;
		QImage picture;
		if (status != 200 || body.isEmpty() || !picture.loadFromData(body)) {
			tryPicture(id, places);
			return;
		}
		picture_coming_ = false;
		const bool png = body.startsWith("\x89PNG");
		QDir().mkpath(kept_);
		const QString file = kept_ + QStringLiteral("/looked-up-") + QString::fromLatin1(QCryptographicHash::hash(body, QCryptographicHash::Sha1).toHex().left(16)) +
		                     (png ? QStringLiteral(".png") : QStringLiteral(".jpg"));
		QFile out(file);
		if (!out.open(QIODevice::WriteOnly) || out.write(body) != body.size()) return;
		out.close();
		chosen_["picture"] = file;
		chosen_["pictureUrl"] = QUrl::fromLocalFile(file);
		chosen_["pictureSize"] = QStringLiteral("%1 \u00d7 %2").arg(picture.width()).arg(picture.height());
	}, 0, false);
}

void Lookup::fetchMissingPictures() {
	if (batch_ || library_->scanning()) return;
	albums_ = library_->missingPictures();
	started_ = saved_ = failures_ = 0;
	batch_ = new Lookup(library_, kept_, this);
	batch_->setAddresses(catalogue_, covers_);
	batch_->setPause(pause_ms_);
	batch_->missing_only_ = true;
	// find() emits changed several times, including before its first request.
	// Coalesce those notifications and advance only once the last request has finished.
	auto* advance = new QTimer(batch_);
	advance->setSingleShot(true);
	connect(batch_, &Lookup::changed, advance, [advance] { advance->start(0); });
	connect(advance, &QTimer::timeout, this, [this, worker = batch_] {
		if (worker == batch_ && !worker->busy()) nextPicture();
	});
	nextPicture();
}

void Lookup::nextPicture() {
	if (started_) {
		const qint64 album = albums_[started_ - 1];
		if (!batch_->chosen_.value("picture").toString().isEmpty()) {
			// A scan, edit or manual cover choice may have happened during the request.
			std::vector<qint64> ids;
			const LookupAlbum now = library_->lookupAlbum(album, &ids, true);
			if (!ids.empty() && ids == batch_->track_ids_ && now.artist == batch_->mine_.artist && now.title == batch_->mine_.title &&
			    batch_->keepPicture(album)) ++saved_;
		}
		failures_ = batch_->failed() ? failures_ + 1 : 0;
		if (failures_ >= 3) {
			finishPictures(batch_->said());
			return;
		}
	}
	if (started_ == albums_.size()) {
		finishPictures(tr("Finished."));
		return;
	}
	const qint64 id = albums_[started_++];
	progress_ = tr("Checking album %1 of %2. Pictures saved: %3.").arg(started_).arg(albums_.size()).arg(saved_);
	batch_->find(id);
	emit picturesChanged();
}

void Lookup::finishPictures(const QString& outcome) {
	batch_->clear();
	batch_->deleteLater();
	batch_ = nullptr;
	progress_ = outcome + QLatin1Char(' ') + tr("Pictures saved: %1 of %2.").arg(saved_).arg(albums_.size());
	albums_.clear();
	if (saved_) library_->rescan();
	emit picturesChanged();
}

void Lookup::stopPictures() {
	if (batch_) finishPictures(tr("Stopped."));
	else {
		progress_.clear();
		emit picturesChanged();
	}
}

bool Lookup::keepPicture(qint64 album) {
	const QString fetched = chosen_.value("picture").toString();
	if (fetched.isEmpty() || !QFile::exists(fetched)) return false;
	// Beside the library file, under a name made of the picture itself: the same picture is one file however often it is kept.
	const QString folder = QFileInfo(text(library_->file())).absolutePath() + QStringLiteral("/pictures");
	QDir().mkpath(folder);
	const QString kept = folder + QLatin1Char('/') + QFileInfo(fetched).fileName().mid(QStringLiteral("looked-up-").size());
	if (!QFile::exists(kept) && !QFile::copy(fetched, kept)) return false;
	return library_->setAlbumPicture(album, kept);
}
