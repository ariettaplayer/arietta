// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/discs.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMetaObject>
#include <QPointer>
#include <QUrl>

#include <chrono>
#include <utility>

#include "app/engine_words.h"
#include "app/lookup_client.h"
#include "app/playback.h"

using namespace arietta;

namespace {
QString text(const std::string& s) { return QString::fromStdString(s); }
constexpr auto kEvery = std::chrono::seconds(2);
// The picture kept for a disc, by its id: a file, or "" where none is (or none any more).
QString kept_picture(const QString& folder, const QString& disc) {
	if (folder.isEmpty() || disc.isEmpty() || disc.contains(QLatin1Char('/'))) return {};
	QFile file(folder + QLatin1Char('/') + disc + QStringLiteral(".json"));
	if (!file.open(QIODevice::ReadOnly)) return {};
	const QString name = QJsonDocument::fromJson(file.readAll()).object().value("picture").toString();
	const QString picture = folder + QLatin1Char('/') + name;
	return !name.isEmpty() && !name.contains(QLatin1Char('/')) && QFile::exists(picture) ? picture : QString();
}

}  // namespace

Discs::Discs(Playback* playback, Lookup* lookup, const QString& kept, bool ask, QObject* parent)
	: QObject(parent), playback_(playback), lookup_(lookup), kept_(kept), ask_(ask) {
	connect(lookup_, &Lookup::changed, this, [this] {
		if (!asked_) return;
		namesFromLookup();
		emit changed();
	});
	connect(playback_, &Playback::trackChanged, this, &Discs::followHeard);
	// A queue kept from before may hold a disc's tracks: their picture is there at once, before a drive was read,
	// and whether or not the disc is in one.
	playback_->setDiscPictures([folder = kept_](const QString& disc) { return kept_picture(folder, disc); });
	watcher_ = std::make_shared<Watcher>();
	watcher_->owner = this;
	if (cd_support()) thread_ = std::thread([w = watcher_] { w->run(); });
}

Discs::~Discs() {
	std::unique_lock lock(watcher_->mutex);
	watcher_->stop = true;     // from here on nothing more is handed to this object
	watcher_->wake.notify_all();
	// A drive that is being read may take seconds to answer (a slow drive spinning up). Quitting
	// does not wait for that: the thread is let go and ends after the answer. (It waited until
	// 2026-12-06, and the music played on meanwhile, two seconds past "quit" in a test.)
	const bool ended = watcher_->wake.wait_for(lock, std::chrono::milliseconds(300), [this] { return watcher_->done; });
	lock.unlock();
	if (thread_.joinable()) {
		if (ended) thread_.join();
		else thread_.detach();
	}
}

bool Discs::supported() const { return cd_support(); }

QString Discs::trackPath() const { return text(cd_path(disc_.device, disc_.id)); }

void Discs::Watcher::run() {
	std::unique_lock lock(mutex);
	while (!stop) {
		if (!eject.empty()) {
			const std::string device = std::exchange(eject, {});
			lock.unlock();
			// The player may hold the drive for a moment after it was stopped.
			std::string why;
			bool ok = false;
			for (int i = 0; i < 12 && !(ok = eject_cd(device, &why)); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(250));
			lock.lock();
			if (!ok && !stop) {
				Discs* to = owner;
				QMetaObject::invokeMethod(to, [to, why] { to->playback_->tellListener(Discs::tr("The disc could not be taken out: %1.").arg(EngineWords::of(why))); }, Qt::QueuedConnection);
			}
			continue;
		}
		lock.unlock();
		Found found = look(false);
		lock.lock();
		// Said to the window only when something changed (look() leaves `device` empty otherwise),
		// and never to a Discs that has gone (it set `stop` under this lock before it went; a call
		// already on its way is dropped with the object).
		if (found.device != "-" && !stop) {
			Discs* to = owner;
			QMetaObject::invokeMethod(to, [to, found] { to->take(found); }, Qt::QueuedConnection);
		}
		wake.wait_for(lock, kEvery, [this] { return stop || !eject.empty(); });
	}
	done = true;
	wake.notify_all();
}

// Every drive, the first with a disc of music first. What is found is compared with what was
// said last: the same again is "-" (nothing to say).
Discs::Found Discs::Watcher::look(bool fresh) {
	std::lock_guard lock(look_mutex);
	if (hold) {
		Found found;
		found.device = "-";
		return found;
	}
	if (fresh) said_once = false;
	Found found;
	found.look = ++looks;
	DiscState best = DiscState::Gone;
	std::string best_device;
	for (const std::string& device : cd_drives()) {
		bool changed = false;
		const bool known = said_once && device == said_device && said_state == DiscState::Disc && !said_id.empty();
		const DiscState state = disc_state(device, &changed, known);
		if (state == DiscState::Disc) {
			if (known && !changed) {
				found.device = "-";
				return found;
			}
			CdDisc disc;
			std::string why;
			if (read_cd(device, disc, &why)) {
				said_once = true;
				said_device = device;
				said_state = DiscState::Disc;
				said_id = disc.id;
				said_why.clear();
				found.ok = true;
				found.device = device;
				found.disc = std::move(disc);
				found.state = DiscState::Disc;
				return found;
			}
			// A disc whose table could not be read (yet): as if it were coming in, unless it has no music.
			if (why == "it holds no music") {
				if ((int)best < (int)DiscState::NoAudio) best = DiscState::NoAudio, best_device = device;
			} else {
				best = DiscState::NotReady, best_device = device;
			}
			continue;
		}
		// The most telling of the rest: coming in, then no access, no music, empty.
		const auto rank = [](DiscState s) {
			switch (s) {
			case DiscState::NotReady: return 4;
			case DiscState::NoAccess: return 3;
			case DiscState::NoAudio: return 2;
			case DiscState::Empty: return 1;
			default: return 0;
			}
		};
		if (rank(state) > rank(best)) best = state, best_device = device;
	}
	if (said_once && said_id.empty() && said_state == best && said_device == best_device) {
		found.device = "-";
		return found;
	}
	said_once = true;
	said_device = best_device;
	said_state = best;
	said_id.clear();
	found.state = best;
	found.device = best_device;
	return found;
}

// Looks now, in the window's thread, and says what is there: also what the watching thread found
// a moment ago and has not handed over yet. (Until 2026-12-06 that was "nothing changed", and
// `App.ACdInTheDrive` failed now and then: the thread had looked first.)
void Discs::lookNow() { take(watcher_->look(true)); }

void Discs::take(const Found& found) {
	if (found.device == "-") return;
	// The watching thread's answer comes by way of the window's events, so one asked for meanwhile
	// (lookNow) is here before it. What the older look saw is no news then, and nobody would put
	// it right: the thread too goes by the later one from then on.
	if (found.look < taken_) return;
	taken_ = found.look;
	const QString state_before = state_;
	switch (found.state) {
	case DiscState::NotReady: state_ = Discs::tr("A disc is being read."); break;
	case DiscState::NoAccess: state_ = Discs::tr("Arietta may not open the drive %1: the system lets only some users read from it.").arg(text(found.device)); break;
	case DiscState::NoAudio: state_ = Discs::tr("The disc in the drive holds no music Arietta can play as a CD."); break;
	default: state_.clear(); break;
	}
	if (found.ok) {
		if (found.disc.id == disc_.id && found.disc.device == disc_.device) {
			if (state_ != state_before) emit changed();
			return;
		}
		disc_ = found.disc;
		lookup_->clear();
		asked_ = false;
		refused_ = false;
		picture_.clear();
		namesFromDisc();
		if (!takeKeptNames() && ask_) lookUp();
		followHeard();
		emit changed();
		emit arrived(title_);
		playback_->noteForListener(title_.isEmpty() ? tr("An audio CD is in the drive (%n track(s)).", "", (int)disc_.tracks.size())
		                                             : Discs::tr("An audio CD is in the drive: \u201c%1\u201d.").arg(title_));
		return;
	}
	if (present()) {
		// The disc is gone. What of it is in the queue stays there, with its names and its picture, and says so
		// when it comes.
		disc_ = {};
		lookup_->clear();
		asked_ = false;
		refused_ = false;
		title_.clear();
		artist_.clear();
		year_.clear();
		picture_.clear();
		names_from_.clear();
		track_names_.clear();
		followHeard();
		emit changed();
		return;
	}
	if (state_ != state_before) emit changed();
}

// What the disc itself says (CD-Text), or nothing.
void Discs::namesFromDisc() {
	title_ = text(disc_.text.title);
	artist_ = text(disc_.text.performer);
	year_.clear();
	genre_ = text(disc_.text.genre);
	release_.clear();
	set_place_ = set_size_ = 0;
	track_names_.clear();
	bool any = !title_.isEmpty();
	for (size_t i = 0; i < disc_.tracks.size(); ++i) {
		const CdText& t = i < disc_.track_text.size() ? disc_.track_text[i] : CdText{};
		track_names_.emplace_back(text(t.title), text(!t.performer.empty() ? t.performer : disc_.text.performer));
		any = any || !t.title.empty();
	}
	names_from_ = any ? QStringLiteral("the disc") : QString();
}

void Discs::lookUp() { lookUpFor(!refused_ && names_from_ != QStringLiteral("you")); }

// `take`: an edition that has this very disc may be taken by itself (not after the listener said
// that what MusicBrainz has is not this disc: it may have this disc's name under another album).
void Discs::lookUpFor(bool take) {
	if (!present()) return;
	asked_ = true;
	LookupAlbum mine;
	mine.title = disc_.text.title;
	mine.artist = disc_.text.performer;
	for (size_t i = 0; i < disc_.tracks.size(); ++i) {
		LookupTrack t;
		t.number = (int)i + 1;
		t.seconds = disc_.tracks[i].seconds();
		if (i < disc_.track_text.size()) t.title = disc_.track_text[i].title;
		mine.tracks.push_back(std::move(t));
	}
	lookup_->findDisc(text(disc_.id), text(disc_.toc), mine, take);
	emit changed();
}

void Discs::choose(const QString& edition) {
	if (edition == QStringLiteral("none")) {
		noneOfThese();
		return;
	}
	if (!asked_) return;
	refused_ = false;
	lookup_->choose(edition);
}

QVariantMap Discs::names() const {
	QVariantList tracks;
	for (size_t i = 0; i < disc_.tracks.size(); ++i) {
		const auto& names = i < track_names_.size() ? track_names_[i] : std::pair<QString, QString>{};
		// The album's artist is no artist of the track's own.
		tracks.push_back(QVariantMap{{"title", names.first}, {"artist", names.second == artist_ ? QString() : names.second}});
	}
	return {{"title", title_}, {"artist", artist_}, {"year", year_}, {"genre", genre_}, {"tracks", tracks}};
}

QString Discs::discId() const { return present() ? text(disc_.id) : QString(); }

// `forDisc`: the disc the names were typed for (discId() when the page was filled): names typed
// for a disc that has since been taken out are not another's.
bool Discs::setNames(const QVariantMap& names, const QString& forDisc) {
	const QVariantList tracks = names.value("tracks").toList();
	if (!present() || ripping_ || forDisc != discId() || tracks.size() != (int)disc_.tracks.size()) return false;
	asked_ = false;                 // before clear(): what the lookup says now is not to be taken
	lookup_->clear();
	if (names_from_ == QStringLiteral("MusicBrainz")) {
		// Its picture belongs to the album it named.
		forgetKeptNames();
		picture_.clear();
		playback_->setPictureOf(trackPath(), {});
	}
	refused_ = false;
	title_ = names.value("title").toString().trimmed();
	artist_ = names.value("artist").toString().trimmed();
	year_ = names.value("year").toString().trimmed();
	genre_ = names.value("genre").toString().trimmed();
	release_.clear();
	set_place_ = set_size_ = 0;
	track_names_.clear();
	for (const QVariant& v : tracks) {
		const QVariantMap t = v.toMap();
		const QString artist = t.value("artist").toString().trimmed();
		track_names_.emplace_back(t.value("title").toString().trimmed(), artist.isEmpty() ? artist_ : artist);
	}
	names_from_ = QStringLiteral("you");
	keepNames();
	rename();
	emit changed();
	return true;
}

void Discs::otherNames() {
	if (!present() || !ask_ || ripping_) return;
	forgetKeptNames();
	refused_ = false;
	namesFromDisc();
	picture_.clear();
	playback_->setPictureOf(trackPath(), {});
	rename();
	lookUpFor(false);
}

void Discs::noneOfThese() {
	if (!present() || ripping_) return;
	asked_ = false;                 // before clear(): what the lookup says now is not this disc's
	lookup_->clear();
	forgetKeptNames();
	namesFromDisc();
	picture_.clear();
	playback_->setPictureOf(trackPath(), {});
	refused_ = true;
	if (!kept_.isEmpty() && !disc_.id.empty()) {
		QDir().mkpath(kept_);
		QFile file(kept_ + QLatin1Char('/') + text(disc_.id) + QStringLiteral(".json"));
		if (file.open(QIODevice::WriteOnly)) file.write(QJsonDocument(QJsonObject{{"none", true}}).toJson());
	}
	rename();
	emit changed();
}

// What the lookup settled on, once it has the disc's tracks; its picture when it comes.
void Discs::namesFromLookup() {
	const QVariantMap chosen = lookup_->chosen();
	const QVariantList tracks = chosen.value("tracks").toList();
	if (chosen.isEmpty() || tracks.size() != (int)disc_.tracks.size()) return;
	const QString title = chosen.value("title").toString(), artist = chosen.value("artist").toString(), year = chosen.value("year").toString();
	std::vector<std::pair<QString, QString>> names;
	for (const QVariant& v : tracks) {
		const QVariantMap t = v.toMap();
		names.emplace_back(t.value("found").toBool() ? t.value("title").toString() : QString(), t.value("artist").toString());
	}
	const bool other_edition = chosen.value("id").toString() != release_;
	const bool changed_else = other_edition || chosen.value("genre").toString() != genre_;
	const bool renamed = title != title_ || artist != artist_ || year != year_ || names != track_names_ || names_from_ != QStringLiteral("MusicBrainz") ||
	                     chosen.value("disc").toInt() != set_place_ || chosen.value("discs").toInt() != set_size_;
	title_ = title;
	artist_ = artist;
	year_ = year;
	genre_ = chosen.value("genre").toString();
	release_ = chosen.value("id").toString();
	set_place_ = chosen.value("disc").toInt();
	set_size_ = chosen.value("discs").toInt();
	track_names_ = std::move(names);
	names_from_ = QStringLiteral("MusicBrainz");
	// The picture, copied to where this disc's names are kept (the lookup's own copy is passing).
	const QString fetched = chosen.value("picture").toString();
	QString picture = other_edition ? QString() : picture_;      // (the other edition's is not this one's)
	if (!fetched.isEmpty() && QFile::exists(fetched)) {
		picture = fetched;
		if (!kept_.isEmpty()) {
			QDir().mkpath(kept_);
			// (Named after what is in it too: another edition's picture under the same name would go on being
			// shown as the one before, by whoever keeps pictures by their addresses.)
			QFile file(fetched);
			QCryptographicHash sum(QCryptographicHash::Sha1);
			if (file.open(QIODevice::ReadOnly)) sum.addData(&file);
			const QString copy = kept_ + QLatin1Char('/') + text(disc_.id) + QLatin1Char('.') + QString::fromLatin1(sum.result().toHex().left(12)) + QLatin1Char('.') + QFileInfo(fetched).suffix();
			if (QFile::exists(copy) || QFile::copy(fetched, copy)) picture = copy;
		}
	}
	const bool new_picture = picture != picture_;
	const QString before = std::exchange(picture_, picture);
	if (new_picture) playback_->setPictureOf(trackPath(), picture_);
	if (new_picture && !kept_.isEmpty() && before.startsWith(kept_ + QLatin1Char('/'))) QFile::remove(before);
	if (renamed || new_picture || changed_else) {
		keepNames();
		if (renamed) rename();
	}
}

void Discs::rename() {
	const std::string path = cd_path(disc_.device, disc_.id);
	const std::string album = title_.isEmpty() ? std::string("Audio CD") : title_.toStdString();
	std::vector<std::pair<std::string, std::string>> names;
	for (size_t i = 0; i < track_names_.size(); ++i)
		names.emplace_back(track_names_[i].first.isEmpty() ? "Track " + std::to_string(i + 1) : track_names_[i].first.toStdString(), track_names_[i].second.toStdString());
	playback_->renameEntries([&](QueueItem& q) {
		if (q.ref.path != path || q.ref.subtrack < 0 || (size_t)q.ref.subtrack >= names.size()) return false;
		const auto& [title, artist] = names[(size_t)q.ref.subtrack];
		if (q.title == title && q.artist == artist && q.album == album) return false;
		q.title = title;
		q.artist = artist;
		q.album = album;
		return true;
	});
}

// Names found or typed for a disc are kept, so that the same disc put in again shows them at
// once and asks nobody. Not the disc's own texts: they are on the disc.
bool Discs::keepNames() const {
	if (kept_.isEmpty() || disc_.id.empty() || (names_from_ != QStringLiteral("MusicBrainz") && names_from_ != QStringLiteral("you"))) return false;
	QJsonArray tracks;
	for (const auto& [title, artist] : track_names_) tracks.push_back(QJsonObject{{"title", title}, {"artist", artist}});
	const QJsonObject kept{{"title", title_}, {"artist", artist_}, {"year", year_}, {"genre", genre_}, {"tracks", tracks},
	                       {"picture", picture_.isEmpty() ? QString() : QFileInfo(picture_).fileName()}, {"edition", release_},
	                       {"from", names_from_ == QStringLiteral("you") ? QStringLiteral("you") : QString()}, {"disc", set_place_}, {"discs", set_size_}};
	QDir().mkpath(kept_);
	QFile file(kept_ + QLatin1Char('/') + text(disc_.id) + QStringLiteral(".json"));
	return file.open(QIODevice::WriteOnly) && file.write(QJsonDocument(kept).toJson()) > 0;
}

bool Discs::takeKeptNames() {
	if (kept_.isEmpty() || disc_.id.empty()) return false;
	QFile file(kept_ + QLatin1Char('/') + text(disc_.id) + QStringLiteral(".json"));
	if (!file.open(QIODevice::ReadOnly)) return false;
	const QJsonObject kept = QJsonDocument::fromJson(file.readAll()).object();
	if (kept.value("none").toBool()) {
		refused_ = true;             // the disc's own names stay, and nobody is asked
		return true;
	}
	const QJsonArray tracks = kept.value("tracks").toArray();
	if (tracks.size() != (int)disc_.tracks.size()) return false;
	title_ = kept.value("title").toString();
	artist_ = kept.value("artist").toString();
	year_ = kept.value("year").toString();
	genre_ = kept.value("genre").toString();
	release_ = kept.value("edition").toString();
	set_place_ = kept.value("disc").toInt();
	set_size_ = kept.value("discs").toInt();
	track_names_.clear();
	for (const QJsonValue& t : tracks) track_names_.emplace_back(t.toObject().value("title").toString(), t.toObject().value("artist").toString());
	names_from_ = kept.value("from").toString() == QStringLiteral("you") ? QStringLiteral("you") : QStringLiteral("MusicBrainz");
	picture_ = kept_picture(kept_, text(disc_.id));
	playback_->setPictureOf(trackPath(), picture_);
	rename();
	return true;
}

// What was kept for this disc: its names and picture, or that none of MusicBrainz's albums is it.
void Discs::forgetKeptNames() {
	if (kept_.isEmpty() || disc_.id.empty()) return;
	const QDir dir(kept_);
	for (const QString& name : dir.entryList({text(disc_.id) + QStringLiteral(".*")}, QDir::Files)) QFile::remove(dir.filePath(name));
}

QString Discs::picture() const { return picture_.isEmpty() ? QString() : QUrl::fromLocalFile(picture_).toString(); }

QVariantList Discs::tracks() const {
	QVariantList out;
	for (size_t i = 0; i < disc_.tracks.size(); ++i) {
		const auto& names = i < track_names_.size() ? track_names_[i] : std::pair<QString, QString>{};
		out.push_back(QVariantMap{{"index", (int)i},
		                          {"number", (int)i + 1},
		                          {"title", names.first.isEmpty() ? Discs::tr("Track %1").arg(i + 1) : names.first},
		                          {"artist", names.second},
		                          {"seconds", disc_.tracks[i].seconds()}});
	}
	return out;
}

QString Discs::said() const {
	if (!present()) return {};
	if (asked_) return lookup_->said();
	if (refused_) return Discs::tr("You said that none of the albums MusicBrainz has is this disc.");
	if (names_from_ == QStringLiteral("you")) return Discs::tr("Kept for this disc, and given to a rip of it.");
	if (names_from_ == QStringLiteral("MusicBrainz")) return Discs::tr("Names found on MusicBrainz when this disc was in the drive before.");
	return {};
}

bool Discs::lookingUp() const { return asked_ && lookup_->busy(); }
bool Discs::lookupFailed() const { return asked_ && lookup_->failed(); }
QVariantList Discs::editions() const { return asked_ ? lookup_->editions() : QVariantList(); }

void Discs::play(int index) {
	if (!present()) return;
	if (ripping_) {
		playback_->noteForListener(Discs::tr("The disc is being ripped; it plays when that is done."));
		return;
	}
	std::vector<QueueItem> items;
	const std::string path = cd_path(disc_.device, disc_.id);
	for (size_t i = 0; i < disc_.tracks.size(); ++i) {
		QueueItem q;
		q.ref = {path, (int)i};
		const auto& names = i < track_names_.size() ? track_names_[i] : std::pair<QString, QString>{};
		q.title = names.first.isEmpty() ? "Track " + std::to_string(i + 1) : names.first.toStdString();
		q.artist = names.second.toStdString();
		q.album = title_.isEmpty() ? std::string("Audio CD") : title_.toStdString();
		q.seconds = disc_.tracks[i].seconds();
		q.group = "cd:" + disc_.id;
		items.push_back(std::move(q));
	}
	if (index < 0) {
		playback_->toQueue(std::move(items), index == -2);
		return;
	}
	playback_->playItems(std::move(items), (size_t)index);
}

void Discs::queue(bool next) { play(next ? -2 : -1); }

void Discs::queueTrack(int index, bool next) {
	if (!present() || index < 0 || index >= (int)disc_.tracks.size()) return;
	if (ripping_) {
		playback_->noteForListener(Discs::tr("The disc is being ripped; it plays when that is done."));
		return;
	}
	QueueItem q;
	q.ref = {cd_path(disc_.device, disc_.id), index};
	const auto& names = (size_t)index < track_names_.size() ? track_names_[(size_t)index] : std::pair<QString, QString>{};
	q.title = names.first.isEmpty() ? "Track " + std::to_string(index + 1) : names.first.toStdString();
	q.artist = names.second.toStdString();
	q.album = title_.isEmpty() ? std::string("Audio CD") : title_.toStdString();
	q.seconds = disc_.tracks[(size_t)index].seconds();
	q.group = "cd:" + disc_.id;
	playback_->toQueue({std::move(q)}, next);
}

void Discs::eject() {
	if (disc_.device.empty() || ripping_) return;
	// A drive that is being read from does not open: what plays from it stops first.
	TrackRef ref;
	qint64 entry = 0;
	double at = 0;
	if (playback_->heardTrack(&ref, &entry, &at) && is_cd_path(ref.path)) playback_->stop();
	{
		std::lock_guard lock(watcher_->mutex);
		watcher_->eject = disc_.device;
	}
	watcher_->wake.notify_all();
}

void Discs::followHeard() {
	TrackRef ref;
	qint64 entry = 0;
	double at = 0;
	const int heard = present() && playback_->heardTrack(&ref, &entry, &at) && ref.path == cd_path(disc_.device, disc_.id) ? ref.subtrack : -1;
	if (heard == heard_) return;
	heard_ = heard;
	emit heardChanged();
}

arietta::RipNames Discs::ripNames() const {
	RipNames n;
	n.album = title_.toStdString();
	n.album_artist = artist_.toStdString();
	n.date = year_.toStdString();
	n.genre = genre_.toStdString();
	n.musicbrainz_release = release_.toStdString();
	if (names_from_ == QStringLiteral("MusicBrainz")) n.musicbrainz_disc = disc_.id;
	if (set_size_ > 1 && set_place_ >= 1 && set_place_ <= set_size_) {
		n.disc = set_place_;          // so that the discs of a set lie side by side ("1-01 ...", "2-01 ...")
		n.discs = set_size_;
	}
	for (size_t i = 0; i < disc_.tracks.size(); ++i) {
		const auto& names = i < track_names_.size() ? track_names_[i] : std::pair<QString, QString>{};
		const CdText& t = i < disc_.track_text.size() ? disc_.track_text[i] : CdText{};
		n.tracks.push_back({names.first.toStdString(), names.second.toStdString(), t.composer});
	}
	n.picture = picture_.toStdString();
	return n;
}

void Discs::setRipping(bool ripping) {
	if (ripping == ripping_) return;
	ripping_ = ripping;
	watcher_->hold = ripping;
	emit changed();
}

void Discs::stopWhatPlaysFromIt() {
	TrackRef ref;
	qint64 entry = 0;
	double at = 0;
	if (playback_->heardTrack(&ref, &entry, &at) && is_cd_path(ref.path)) playback_->stop();
}
