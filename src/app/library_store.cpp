// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/library_store.h"
#include "library/text.h"
#include <algorithm>
#include <map>
#include <set>

#include <filesystem>
#include <unordered_map>
#include <unordered_set>
#include <QSet>
#include <QJsonArray>
#include <QCoreApplication>
#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLocale>

#include "app/file_manager.h"
#include "app/tools.h"
#include "app/languages.h"
#include <QMetaObject>
#include <QRandomGenerator>
#include <QThreadPool>
#include <QTimer>

#include <cctype>
#include <cstdlib>
#ifdef __GLIBC__
#include <malloc.h>
#endif

#include "engine/m3u.h"
#include "engine/radio.h"
#include "library/loudness_job.h"
#include "library/convert.h"
#include "library/names_job.h"
#include "library/player_import.h"
#include "library/playlist_file.h"
#include "library/open_paths.h"
#include "library/scanner.h"

using namespace arietta;

namespace {

const QStringList kAlbumRoles = {"albumId", "title", "artist", "year", "format", "channels", "tracks", "cover", "seconds"};
const QStringList kTrackRoles = {"trackId", "albumId", "disc", "number", "title", "artist", "album", "seconds", "format", "discHeader", "alternate", "guessed", "rating", "year", "plays", "played", "added",
                                 "rate", "bits", "note"};
const QStringList kPersonRoles = {"personId", "name", "albums", "tracks"};
const QStringList kWorkRoles = {"key", "work", "albumId", "albumTitle", "performers", "year", "tracks", "count", "seconds"};
const QStringList kFolderRoles = {"key", "name"};
const QStringList kPlaylistRoles = {"playlistId", "name", "entries", "seconds", "smart", "found", "file"};
const QStringList kStationRoles = {"stationId", "name", "url", "genre", "plays"};
const QStringList kEntryRoles = {"entryId", "trackId", "albumId", "title", "artist", "album", "seconds", "format", "missing", "outside"};

QString text(const std::string& s) { return QString::fromUtf8(s.data(), (qsizetype)s.size()); }

// The picture of an album as the views ask for it; the part behind "?" makes a changed picture a
// new one: its path, and the mark of its file (another picture under the same name has another).
QString cover_url(const AlbumRow& a) {
	if (a.cover.empty()) return {};
	return QStringLiteral("image://cover/%1?%2-%3").arg(a.id).arg(qHash(text(a.cover))).arg(QString::number((quint64)a.cover_mark, 16));
}

}  // namespace

LibraryStore::LibraryStore(const QString& file, QObject* parent, bool quick)
	: QObject(parent), file_(file.toStdString()), library_(file_), tracks_(kTrackRoles), composers_(kPersonRoles), composer_works_(kWorkRoles), albums_(kAlbumRoles), artists_(kPersonRoles), album_tracks_(kTrackRoles), artist_albums_(kAlbumRoles),
	  found_artists_(kPersonRoles), found_albums_(kAlbumRoles), found_tracks_(kTrackRoles), playlists_(kPlaylistRoles), playlist_entries_(kEntryRoles),
	  rule_tracks_(kTrackRoles),
	  folder_folders_(kFolderRoles), folder_tracks_(kTrackRoles), stations_(kStationRoles) {
	// What another computer changes on a network share no watch sees: such folders are looked
	// through again a while after each scan (watch.h).
	share_look_.setSingleShot(true);
	connect(&share_look_, &QTimer::timeout, this, [this] { rescan(); });
	plan_pool_.setMaxThreadCount(1);
	count_pool_.setMaxThreadCount(1);
	search_pool_.setMaxThreadCount(1);
	smart_later_.setSingleShot(true);
	smart_later_.setInterval(1500);
	connect(&smart_later_, &QTimer::timeout, this, [this] { reloadPlaylists(); });
	// The event comes for each translator put in or taken out: one remaking after them all.
	retranslate_.setSingleShot(true);
	retranslate_.setInterval(0);
	connect(&retranslate_, &QTimer::timeout, this, [this] {
		reload();
		sayLoudness();
	});
	if (QCoreApplication::instance()) QCoreApplication::instance()->installEventFilter(this);
	if (quick && file_ != ":memory:") {
		readTheRest();
		return;
	}
	reload();
	sayLoudness();
}

void LibraryStore::readTheRest() {
	guarded([&] {
		empty_ = !library_.any_tracks();
		reloadAlbums();
		albums_all_ = albums_.count();
	});
	starting_ = true;
	reloadPlaylists();
	reloadStations();
	++reload_number_;
	start_thread_ = std::thread([this, all = albums_view_.isEmpty(), before = reload_number_] {
		std::unique_ptr<ScanView> prepared;
		try {
			Library library(file_);
			prepared = std::make_unique<ScanView>(library, all, false, true);
		} catch (const std::exception&) {
			// (Said by the window's own reading, below.)
		}
		QMetaObject::invokeMethod(this, [this, before, prepared = std::move(prepared)] {
			starting_ = false;
			// Read anew meanwhile (a scan's step, a correction): everything is there already.
			if (before == reload_number_) {
				reload(prepared.get());
				reload_number_ = before;       // (a scan begun meanwhile may bring its lists: they are newer)
			}
			sayLoudness();
		}, Qt::QueuedConnection);
	});
}

LibraryStore::~LibraryStore() {
	cancelSearch();
	search_pool_.waitForDone();
	stop_scan_ = true;
	stop_measure_ = true;
	if (watch_) watch_->stop();                 // (the scan waits for it first)
	if (start_thread_.joinable()) start_thread_.join();
	if (scan_thread_.joinable()) scan_thread_.join();
	if (measure_thread_.joinable()) measure_thread_.join();
	stop_names_ = true;
	if (names_thread_.joinable()) names_thread_.join();
	if (import_thread_.joinable()) import_thread_.join();
	stop_convert_ = true;
	if (convert_thread_.joinable()) convert_thread_.join();
	stop_relocation_ = true;
	if (relocation_thread_.joinable()) relocation_thread_.join();
	++plan_asked_;
	plan_pool_.clear();
	plan_pool_.waitForDone();
	count_pool_.clear();
	count_pool_.waitForDone();
	watch_.reset();
}

// --- Loudness ----------------------------------------------------------------------------------------

void LibraryStore::sayLoudness() {
	guarded([&] {
		const Library::LoudnessCount c = library_.loudness_count();
		if (c.tracks == 0) loudness_text_.clear();
		else if (c.measured >= c.tracks) loudness_text_ = tr("The loudness of all %n track(s) is measured.", "", c.tracks);
		else if (c.from_tags > 0)
			loudness_text_ = tr("The loudness of %1 of %n track(s) is measured, and the files' tags state it for %2 more.", "", c.tracks).arg(c.measured).arg(c.from_tags);
		else
			loudness_text_ = tr("The loudness of %1 of %n track(s) is measured.", "", c.tracks).arg(c.measured);
		emit measureChanged();
	});
}

void LibraryStore::keepMeasured(bool on) {
	keep_measured_ = on;
	if (on && !scanning_ && !stop_measure_) measure(false);
}

// An explicit stop also pauses automatic work until Measure is requested again.
// A shutdown only cancels the worker after Playback has saved the running state.
void LibraryStore::stopMeasuring() {
	stop_measure_ = true;
	emit measureChanged();
}

void LibraryStore::waitForMeasuring() {
	while (measuring_) {
		if (measure_thread_.joinable()) measure_thread_.join();
		QCoreApplication::sendPostedEvents(this, QEvent::MetaCall);
	}
}

void LibraryStore::measureLoudness() { measure(true); }

void LibraryStore::measure(bool asked) {
	if (measuring_) {
		measure_after_ = true;                 // (what a scan found new meanwhile is not in the running one's list)
		return;
	}
	if (asked) not_measured_.clear();
	std::set<int64_t> passed_over = not_measured_;
	if (measure_thread_.joinable()) measure_thread_.join();
	measuring_ = true;
	stop_measure_ = measure_anew_ = measure_after_ = false;
	loudness_text_ = tr("Looking for music that has not been measured");
	emit measureChanged();
	// Like the scan: a connection of its own, and helper processes that do the decoding.
	measure_thread_ = std::thread([this, passed_over = std::move(passed_over)] {
		QString outcome;
		std::vector<int64_t> failed;
		try {
			Library library(file_);
			MeasureOptions options;
			options.passed_over = passed_over;
			options.cancelled = [this] { return stop_measure_ || measure_anew_; };
			auto last = std::chrono::steady_clock::now() - std::chrono::seconds(1);
			options.progress = [this, &last](const MeasureProgress& p) {
				const auto now = std::chrono::steady_clock::now();
				if (p.tracks == 0 || now - last < std::chrono::milliseconds(250)) return;
				last = now;
				const QString said = tr("Measuring the loudness: %1 of %n track(s)", "", (int)p.tracks).arg(p.tracks_done);
				QMetaObject::invokeMethod(this, [this, said] {
					loudness_text_ = said;
					emit measureChanged();
				}, Qt::QueuedConnection);
			};
			const MeasureResult r = measure_library(library, options);
			failed = r.failed;
			if (!r.problems.empty()) outcome = r.problems.size() == 1 ? tr("One track could not be measured: %1").arg(text(r.problems[0].first)) : tr("%n track(s) could not be measured.", "", (int)r.problems.size());
		} catch (const std::exception& e) {
			outcome = QString::fromUtf8(e.what());
		}
		QMetaObject::invokeMethod(this, [this, outcome, failed] {
			measuring_ = false;
			not_measured_.insert(failed.begin(), failed.end());
			if ((measure_anew_ || measure_after_) && !stop_measure_) measure(false);
			else sayLoudness();
			if (!outcome.isEmpty()) say(outcome);
		}, Qt::QueuedConnection);
	});
}

void LibraryStore::watchFolders(FolderWatch::Options options) {
	guarded([&] {
		look_at_shares_ = true;
		share_look_.setInterval((int)std::min<long long>(options.look_at_shares.count(), 24LL * 3600 * 1000));
		if (!watch_ && FolderWatch::available()) {
			// The watch speaks from a thread of its own; the scan is started from this one.
			watch_ = std::make_unique<FolderWatch>([this] { QMetaObject::invokeMethod(this, [this] { rescan(); }, Qt::QueuedConnection); }, options);
			watchRoots();
		}
		if (!library_.roots().empty()) rescan();
	});
}

void LibraryStore::watchRoots() {
	guarded([&] {
		if (!watch_) return;
		std::vector<std::string> roots;
		for (const Library::Root& r : library_.roots()) roots.push_back(r.path);
		watch_->set_roots(std::move(roots));
	});
}

QString LibraryStore::watchText() const {
	if (!watch_) return {};
	const FolderWatch::State s = watch_->state();
	if (s.failed) return tr("These folders cannot be watched now: the system gives Arietta no way to (it allows only so many, and other programs have them). What changes is found by \"Scan again\".");
	QString said = s.folders == 0 ? QString() : tr("New music in these folders is taken in by itself.");
	if (s.unreachable > 0) said += QLatin1Char(' ') + tr("%n folder(s) cannot be reached now and will be looked for again.", "", s.unreachable);
#ifdef _WIN32
	if (s.refused > 0)
		said += QLatin1Char(' ') + tr("%n library folder(s) are not watched, because the system reports no changes there (or watches no more): what changes there is found by \"Scan again\".", "", s.refused);
#else
	if (s.refused > 0)
		said += QLatin1Char(' ') + tr("%1 of %n folder(s) are not watched, because the system allows no more (fs.inotify.max_user_watches): what changes there is found by \"Scan again\".", "", s.refused + s.folders).arg(s.refused);
#endif
	if (shares_ > 0 && look_at_shares_)
		said += QLatin1Char(' ') +
		        tr("%n library folder(s) lie on a network share, where nothing tells this computer what another one changes: they are looked through again every %1 minutes.", "", shares_)
		            .arg(std::max(1, share_look_.interval() / 60000));
	return said.trimmed();
}

void LibraryStore::waitForScan() {
	while (scanning_) {
		if (scan_thread_.joinable()) scan_thread_.join();
		QCoreApplication::sendPostedEvents(this, QEvent::MetaCall);
	}
}

QString LibraryStore::timeText(double seconds) {
	const qint64 s = (qint64)(seconds + 0.5);
	if (s >= 3600) return QStringLiteral("%1:%2:%3").arg(s / 3600).arg(s / 60 % 60, 2, 10, QLatin1Char('0')).arg(s % 60, 2, 10, QLatin1Char('0'));
	return QStringLiteral("%1:%2").arg(s / 60).arg(s % 60, 2, 10, QLatin1Char('0'));
}

QVariantList LibraryStore::albumRow(const AlbumRow& a) {
	return {(qint64)a.id, text(a.title), text(a.artist), a.year, text(a.format), a.channels, a.tracks, cover_url(a), a.seconds};
}

QVariantList LibraryStore::trackRow(const TrackRow& t, bool disc_header) {
	QString header;
	if (disc_header) header = t.disc_subtitle.empty() ? tr("Disc %1").arg(t.disc) : tr("Disc %1 · %2").arg(t.disc).arg(text(t.disc_subtitle));
	const int year = t.date.size() >= 4 && std::isdigit((unsigned char)t.date[0]) ? std::atoi(t.date.substr(0, 4).c_str()) : 0;
	return {(qint64)t.id, (qint64)t.album_id, t.disc, t.track, text(t.title), text(t.artist), text(t.album), t.seconds, text(t.format_label()), header, t.alternate, t.guessed != 0, t.rating,
	        year, t.play_count, (qint64)t.last_played, (qint64)t.added, t.rate, t.bits, text(t.note)};
}

QueueItem LibraryStore::item(const TrackRow& t) { return arietta::queue_item(t); }

// --- The albums page and the tracks page: what they are narrowed to, and their order ---

std::string LibraryStore::choicesRule(const QVariantMap& view) {
	Browse b;
	b.kind = view.value(QStringLiteral("kind")).toString().toStdString();
	b.channels = view.value(QStringLiteral("channels")).toString().toStdString();
	b.genre = view.value(QStringLiteral("genre")).toString().toStdString();
	b.decade = view.value(QStringLiteral("decade")).toInt();
	b.words = view.value(QStringLiteral("words")).toString().toStdString();
	return browse_rule(b);
}

AlbumQuery LibraryStore::albumsQuery(TrackQuery& having) const {
	AlbumQuery q;
	using Order = AlbumQuery::Order;
	static const std::pair<const char*, Order> kOrders[] = {{"artist", Order::Artist}, {"title", Order::Title}, {"year", Order::Year}, {"added", Order::Added},
	                                                        {"played", Order::Played}, {"plays", Order::Plays}, {"length", Order::Length}, {"rating", Order::Rating},
	                                                        {"tracks", Order::Tracks}, {"format", Order::Format}, {"random", Order::Random}};
	const QString sort = albums_view_.value(QStringLiteral("sort")).toString();
	for (const auto& [name, order] : kOrders)
		if (sort == QLatin1String(name)) q.order = order;
	q.descending = albums_view_.value(QStringLiteral("down")).toBool();
	q.seed = albums_seed_;
	// The choices make a rule of words the program wrote itself; one that is no rule (it cannot
	// be) would narrow nothing.
	if (parse_query(choicesRule(albums_view_), (int64_t)QDateTime::currentSecsSinceEpoch(), having)) q.having = &having;
	return q;
}

void LibraryStore::setAlbumsView(const QVariantMap& view) {
	if (view == albums_view_) return;
	const bool shuffled = view.value(QStringLiteral("sort")).toString() == QLatin1String("random") && albums_view_.value(QStringLiteral("sort")).toString() != QLatin1String("random");
	albums_view_ = view;
	if (shuffled) albums_seed_ = QRandomGenerator::global()->bounded(1u, 1000000u);
	emit albumsViewChanged();
	reloadAlbums();
}

void LibraryStore::shuffleAlbums() {
	albums_seed_ = QRandomGenerator::global()->bounded(1u, 1000000u);
	reloadAlbums();
}

void LibraryStore::reloadAlbums() {
	guarded([&] {
		TrackQuery having;
		QVector<QVariantList> rows;
		for (const AlbumRow& a : library_.albums(albumsQuery(having))) rows.push_back(albumRow(a));
		albums_.update(std::move(rows));
	});
}

void LibraryStore::setTracksView(const QVariantMap& view) {
	if (view == tracks_view_) return;
	// The columns shown are no part of what is found: another choice of them reads nothing anew.
	QVariantMap was = tracks_view_, now = view;
	was.remove(QStringLiteral("columns"));
	now.remove(QStringLiteral("columns"));
	tracks_view_ = view;
	emit tracksViewChanged();
	if (was != now) reloadTracks();
}

void LibraryStore::lookAtTracks() {
	if (tracks_wanted_) return;
	tracks_wanted_ = true;
	reloadTracks();
}

QString LibraryStore::viewRule(const QString& which) {
	if (which == QLatin1String("albums")) return text(choicesRule(albums_view_));
	std::string rule = choicesRule(tracks_view_);
	const QString sort = tracks_view_.value(QStringLiteral("sort")).toString();
	if (!sort.isEmpty()) rule += (rule.empty() ? "order by " : " order by ") + sort.toStdString() + (tracks_view_.value(QStringLiteral("down")).toBool() ? " down" : "");
	return text(rule);
}

struct LibraryStore::TrackTable {
	QVector<QVariantList> rows;
	double seconds = 0;
	bool unchanged = false;

	TrackTable(Library& library, const QString& rule) {
		TrackQuery query;
		if (!parse_query(rule.toStdString(), (int64_t)QDateTime::currentSecsSinceEpoch(), query)) return;
		const auto found = library.tracks_where(query);
		rows.reserve((qsizetype)found.size());
		for (const TrackRow& t : found) {
			rows.push_back(trackRow(t, false));
			seconds += t.seconds;
		}
	}
};

void LibraryStore::reloadTracks(TrackTable* prepared) {
	if (!tracks_wanted_) return;
	++tracks_revision_;
	guarded([&] {
		std::unique_ptr<TrackTable> current;
		if (!prepared) {
			current = std::make_unique<TrackTable>(library_, viewRule(QStringLiteral("tracks")));
			prepared = current.get();
		}
		tracks_time_ = timeText(prepared->seconds);
		if (!prepared->unchanged) tracks_.update(std::move(prepared->rows));
		emit tracksShown();
	});
}

static QVariantMap choices_for(Library& library) {
	QVariantList formats, genres, decades;
	for (const auto& [name, count] : library.formats()) formats.push_back(QVariantMap{{"name", text(name)}, {"tracks", count}});
	for (const GenreRow& g : library.genres()) genres.push_back(text(g.name));
	for (const int d : library.decades()) decades.push_back(d);
	return {{"formats", formats}, {"genres", genres}, {"decades", decades}};
}

QVariantMap LibraryStore::browseChoices() {
	if (starting_) return {};                 // a moment later (contentChanged)
	if (browse_choices_.isEmpty()) guarded([&] { browse_choices_ = choices_for(library_); });
	return browse_choices_;
}

static QVector<QVariantList> person_rows(const std::vector<PersonRow>& people) {
	QVector<QVariantList> rows;
	for (const auto& p : people) rows.push_back({(qint64)p.id, text(p.name), p.albums, p.tracks});
	return rows;
}

// The database work for the lists which are always refreshed after a scan.
// Only the UI thread touches the models. Filtered album views still use the
// live query so a changed sort or filter cannot be overwritten by the scan.
struct LibraryStore::ScanView {
	LibrarySummary counts;
	std::unique_ptr<TrackTable> tracks;
	quint64 tracks_revision = 0;
	QVector<QVariantList> artists, composers, albums;
	QVariantMap choices;
	bool all_albums = false, every_composer = false;

	ScanView(Library& library, bool all, bool every, bool browsing)
	    : counts(library.summary()), artists(person_rows(library.people(Role::AlbumArtist))),
	      composers(person_rows(every ? library.people(Role::Composer) : library.classical_composers())),
	      all_albums(all), every_composer(every) {
		if (all) {
			albums.reserve(counts.albums);
			for (const auto& a : library.albums()) albums.push_back(albumRow(a));
		}
		if (browsing) choices = choices_for(library);
	}
};

std::vector<QueueItem> LibraryStore::shownTracksItems() {
	QList<qint64> ids;
	ids.reserve(tracks_.count());
	for (int i = 0; i < tracks_.count(); ++i) ids.push_back(tracks_.value(i, "trackId").toLongLong());
	return trackItems(ids);
}

void LibraryStore::reload(ScanView* prepared) {
	++reload_number_;
	starting_ = false;
	person_covers_.clear();
	guarded([&] {
		browse_choices_ = prepared ? std::move(prepared->choices) : QVariantMap{};
		if (prepared && prepared->all_albums && albums_view_.isEmpty()) albums_.update(std::move(prepared->albums));
		else reloadAlbums();
		reloadTracks(prepared && prepared->tracks_revision == tracks_revision_ ? prepared->tracks.get() : nullptr);
		artists_.update(prepared ? std::move(prepared->artists) : person_rows(library_.people(Role::AlbumArtist)));
		if (prepared && prepared->every_composer == every_composer_) composers_.update(std::move(prepared->composers));
		else reloadComposers();
		if (shown_composer_ != 0) fillComposerWorks(true);
		const LibrarySummary s = prepared ? std::move(prepared->counts) : library_.summary();
		counts_ = s;
		empty_ = s.tracks == 0;
		albums_all_ = s.albums;
		summary_ = empty_ ? QString()
		                  : tr("%n track(s)", "", (int)s.tracks) + QStringLiteral(" · ") + tr("%n album(s)", "", (int)s.albums) + QStringLiteral(" · ") +
		                        tr("%n artist(s)", "", (int)s.artists) + QStringLiteral(" · ") + timeText(s.seconds);
		emit contentChanged();
		emit issuesChanged();
		emit foldersChanged();
		if (open_album_) openAlbum(open_album_);
		if (shown_artist_) showArtist(shown_artist_);
		if (!last_search_.isEmpty()) search(last_search_);
		reloadPlaylists();
		reloadStations();
		if (folder_shown_) openFolder(open_folder_);
	});
}

bool LibraryStore::eventFilter(QObject* watched, QEvent* event) {
	if (event->type() == QEvent::LanguageChange && watched == QCoreApplication::instance()) retranslate_.start();
	return QObject::eventFilter(watched, event);
}

// --- Folders ---------------------------------------------------------------------------------------

bool LibraryStore::placeOf(const QString& key, Library::Root& root, std::string& inside) {
	const qsizetype bar = key.indexOf(QLatin1Char('|'));
	const std::vector<Library::Root> roots = library_.roots();
	if (bar < 0) {
		// The top: with one library folder, that folder itself.
		if (roots.size() != 1) return false;
		root = roots[0];
		inside.clear();
		return true;
	}
	const qint64 id = key.left(bar).toLongLong();
	for (const Library::Root& r : roots)
		if (r.id == id) {
			root = r;
			inside = key.mid(bar + 1).toStdString();
			return true;
		}
	return false;
}

void LibraryStore::openFolder(const QString& wanted) {
	guarded([&] {
		folder_shown_ = true;
		QString key = wanted;
		Library::Root root;
		std::string inside;
		bool found = placeOf(key, root, inside);
		if (!found && !key.isEmpty()) {
			key.clear();                                 // a folder that is gone from the library: back to the top
			found = placeOf(key, root, inside);
		}
		const bool same = key == open_folder_;
		open_folder_ = key;
		if (!same) folder_words_.clear();
		folder_places_.clear();
		// (Every word typed, anywhere in any of the texts, as the other pages' filters have it.)
		std::vector<std::string> wanted_words;
		for (const QString& word : folder_words_.split(QLatin1Char(' '), Qt::SkipEmptyParts))
			if (std::string folded = fold(word.toStdString()); !folded.empty()) wanted_words.push_back(std::move(folded));
		const auto shown = [&](const std::string& names) {
			const std::string folded = wanted_words.empty() ? std::string() : fold(names);
			return std::all_of(wanted_words.begin(), wanted_words.end(), [&](const std::string& word) { return folded.find(word) != std::string::npos; });
		};
		QVector<QVariantList> folders, tracks;
		QVariantList crumbs;                             // the way down to this folder: a name and a key each
		folder_.clear();
		if (found) {
			const QString prefix = QString::number(root.id) + QLatin1Char('|');
			const bool only_root = library_.roots().size() == 1;
			const FolderListing listing = library_.folder(root.id, inside);
			for (const std::string& name : listing.folders)
				if (shown(name)) folders.push_back({prefix + text(inside.empty() ? name : inside + "/" + name), text(name)});
			for (size_t i = 0; i < listing.tracks.size(); ++i) {
				const TrackRow& t = listing.tracks[i];
				if (!shown(t.title + "\n" + t.artist + "\n" + t.album + "\n" + t.path.substr(t.path.rfind('/') + 1))) continue;
				tracks.push_back(trackRow(t, false));
				folder_places_.push_back((int)i);
			}
			if (!only_root) crumbs.push_back(QVariantMap{{"name", tr("Folders")}, {"key", QString()}});
			crumbs.push_back(QVariantMap{{"name", text(root.path)}, {"key", only_root ? QString() : prefix}});
			std::string so_far;
			size_t at = 0;
			while (at < inside.size()) {
				size_t end = inside.find('/', at);
				if (end == std::string::npos) end = inside.size();
				so_far = inside.substr(0, end);
				crumbs.push_back(QVariantMap{{"name", text(inside.substr(at, end - at))}, {"key", prefix + text(so_far)}});
				at = end + 1;
			}
			folder_ = {{"key", key}, {"path", text((root.path == "/" ? std::string() : root.path) + (inside.empty() ? "" : "/" + inside))}, {"top", false}};
		} else {
			// The top, with several library folders (or none).
			for (const Library::Root& r : library_.roots())
				if (shown(r.path)) folders.push_back({QString::number(r.id) + QLatin1Char('|'), text(r.path)});
			crumbs.push_back(QVariantMap{{"name", tr("Folders")}, {"key", QString()}});
			folder_ = {{"key", QString()}, {"path", QString()}, {"top", true}};
		}
		folder_.insert("crumbs", crumbs);
		folder_.insert("tracks", (int)tracks.size());
		folder_.insert("words", folder_words_);
		if (same) {
			folder_folders_.update(std::move(folders));
			folder_tracks_.update(std::move(tracks));
		} else {
			folder_folders_.reset(std::move(folders));
			folder_tracks_.reset(std::move(tracks));
		}
		emit folderChanged();
	});
}

void LibraryStore::filterFolder(const QString& words) {
	if (words == folder_words_) return;
	folder_words_ = words;
	openFolder(open_folder_);
}

QVariantList LibraryStore::folderTrackIds(const QString& key) {
	QVariantList ids;
	for (const QueueItem& i : folderItems(key, true)) ids.push_back((qint64)i.library_track);
	return ids;
}

std::vector<QueueItem> LibraryStore::folderItems(const QString& key, bool below) {
	std::vector<QueueItem> items;
	guarded([&] {
		Library::Root root;
		std::string inside;
		if (placeOf(key, root, inside)) {
			for (const TrackRow& t : below ? library_.tracks_under(root.id, inside) : library_.folder(root.id, inside).tracks) items.push_back(item(t));
		} else if (key.isEmpty() && below) {
			for (const Library::Root& r : library_.roots())
				for (const TrackRow& t : library_.tracks_under(r.id, "")) items.push_back(item(t));
		}
	});
	return items;
}

// --- Playlists -------------------------------------------------------------------------------------

void LibraryStore::reloadPlaylists() {
	guarded([&] {
		constexpr double kLong = 20;       // more than a frame of the window
		const bool beside = file_ != ":memory:" && (starting_ || counted_ms_ > kLong || count_pool_.activeThreadCount() > 0);
		const auto began = std::chrono::steady_clock::now();
		++count_asked_;                    // what a thread still counts is older than this
		std::vector<PlaylistRow> all = library_.playlists(!beside);
		if (beside) {
			bool smart = false;
			for (PlaylistRow& p : all) {
				if (!p.smart) continue;
				smart = true;
				const auto [entries, seconds] = smart_counts_.value(p.id);
				p.entries = entries;
				p.seconds = seconds;
			}
			showPlaylists(all);
			if (smart) countSmartLists();
		} else {
			counted_ms_ = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - began).count();
			showPlaylists(all);
		}
		if (open_playlist_) openPlaylist(open_playlist_);
	});
}

void LibraryStore::showPlaylists(const std::vector<PlaylistRow>& all) {
	QVector<QVariantList> rows;
	for (const PlaylistRow& p : all) {
		rows.push_back({(qint64)p.id, text(p.name), p.entries, p.seconds, p.smart, p.found, QDir::toNativeSeparators(text(p.file))});
		if (p.smart) smart_counts_[p.id] = {p.entries, p.seconds};
	}
	playlists_.update(std::move(rows));
}

void LibraryStore::countSmartLists() {
	count_pool_.clear();
	count_pool_.start([this, asked = ++count_asked_, file = file_] {
		std::vector<PlaylistRow> all;
		const auto began = std::chrono::steady_clock::now();
		try {
			Library reader(file);
			all = reader.playlists();
		} catch (const std::exception&) {
			return;                        // (the next change counts again)
		}
		const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - began).count();
		QMetaObject::invokeMethod(this, [this, asked, ms, all = std::move(all)] {
			if (asked != count_asked_) return;   // asked again since
			counted_ms_ = ms;
			showPlaylists(all);
		}, Qt::QueuedConnection);
	});
}

// --- Stations --------------------------------------------------------------------------------------

void LibraryStore::reloadStations() {
	guarded([&] {
		QVector<QVariantList> rows;
		for (const StationRow& s : library_.stations()) rows.push_back({(qint64)s.id, text(s.name), text(s.url), text(s.genre), s.plays});
		stations_.update(std::move(rows));
	});
}

qint64 LibraryStore::addStation(const QString& name, const QString& url) {
	const QString address = url.trimmed();
	if (!is_stream_url(address.toStdString())) {
		say(tr("A station's address begins with http:// or https://."));
		return 0;
	}
	qint64 id = 0;
	guarded([&] {
		StationRow s;
		s.name = name.trimmed().isEmpty() ? station_name_of(address.toStdString()) : name.trimmed().toStdString();
		s.url = address.toStdString();
		// Kept already: given a name, it is that station's new name.
		if (const int64_t there = library_.find_station(s.url); there && !name.trimmed().isEmpty()) library_.rename_station(there, s.name);
		id = library_.add_station(s);
	});
	reloadStations();
	return id;
}

qint64 LibraryStore::keepStation(const StationRow& station) {
	if (!is_stream_url(station.url)) return 0;
	qint64 id = 0;
	guarded([&] { id = library_.add_station(station); });
	reloadStations();
	return id;
}

void LibraryStore::renameStation(qint64 id, const QString& name) {
	guarded([&] { library_.rename_station(id, name.toStdString()); });
	reloadStations();
}

void LibraryStore::removeStation(qint64 id) {
	guarded([&] { library_.remove_station(id); });
	reloadStations();
}

void LibraryStore::moveStation(qint64 id, int to) {
	guarded([&] { library_.move_station(id, to); });
	reloadStations();
}

int LibraryStore::importStations(const QUrl& file) {
	const std::string path = (file.isLocalFile() ? file.toLocalFile() : file.toString()).toStdString();
	std::vector<StationEntry> found;
	std::string error;
	PlaylistFile list;
	if (read_playlist(path, list, &error))
		for (const PlaylistFileEntry& e : list.entries)
			if (is_stream_url(e.ref.path)) found.push_back({e.ref.path, e.title});
	int added = 0;
	guarded([&] {
		for (const StationEntry& e : found) {
			if (library_.find_station(e.url)) continue;
			StationRow s;
			s.name = !e.title.empty() ? e.title : station_name_of(e.url);
			s.url = e.url;
			added += library_.add_station(s) != 0;
		}
	});
	reloadStations();
	if (!error.empty()) say(text(error));
	else if (found.empty()) say(tr("%1 names no station.").arg(QString::fromStdString(std::filesystem::path(path).filename().string())));
	else if (added == 0) say(tr("The stations of %1 are kept already.").arg(QString::fromStdString(std::filesystem::path(path).filename().string())));
	return added;
}

void LibraryStore::stationHeard(const std::string& url) {
	guarded([&] { library_.station_heard(url); });
	reloadStations();
}

void LibraryStore::openPlaylist(qint64 id) {
	guarded([&] {
		const bool same = id == open_playlist_;
		open_playlist_ = id;
		playlist_.clear();
		QVector<QVariantList> rows;
		PlaylistRow p;
		if (library_.playlist(id, p)) {
			playlist_ = {{"playlistId", (qint64)p.id}, {"name", text(p.name)},  {"entries", p.entries},          {"duration", timeText(p.seconds)},
			             {"smart", p.smart},           {"rule", text(p.rule)},  {"problem", text(p.rule_problem)}, {"found", p.found},
			             {"file", QDir::toNativeSeparators(text(p.file))}};
			for (const PlaylistEntry& e : library_.playlist_entries(id)) {
				const TrackRow& t = e.track;
				rows.push_back({(qint64)e.id, (qint64)(e.in_library ? t.id : 0), (qint64)t.album_id, text(t.title), text(!t.artist.empty() ? t.artist : t.album_artist), text(t.album),
				                t.seconds, e.in_library ? text(t.format_label()) : QString(), !e.there, !e.in_library});
			}
		}
		if (same) playlist_entries_.update(std::move(rows));
		else playlist_entries_.reset(std::move(rows));
		emit playlistChanged();
	});
}

QVariantMap LibraryStore::tryRule(const QString& rule, bool show, qint64 playlist) {
	QVariantMap said;
	guarded([&] {
		const std::string typed = rule.toStdString();
		TrackQuery query;
		QueryError error;
		QVector<QVariantList> rows;
		if (!library_.parse_rule(typed, query, &error, playlist)) {
			// The place is counted in bytes there and in letters here.
			said = {{"ok", false}, {"error", text(error.what)}, {"at", (int)QString::fromUtf8(typed.data(), (qsizetype)std::min(error.at, typed.size())).size()}};
		} else {
			int entries = 0;
			double seconds = 0;
			library_.totals_where(query, entries, seconds);
			said = {{"ok", true}, {"tracks", entries}, {"duration", timeText(seconds)}};
			if (show) {
				// Enough to see what the rule does; the playlist itself holds all of it.
				if (query.limit_tracks == 0 || query.limit_tracks > 300) query.limit_tracks = 300;
				for (const TrackRow& t : library_.tracks_where(query)) rows.push_back(trackRow(t, false));
			}
		}
		if (show) rule_tracks_.reset(std::move(rows));
	});
	return said;
}

qint64 LibraryStore::newSmartPlaylist(const QString& name, const QString& rule) {
	qint64 id = 0;
	guarded([&] {
		id = library_.add_smart_playlist(name.toStdString(), rule.toStdString());
		if (id) reloadPlaylists();
	});
	return id;
}

bool LibraryStore::setPlaylistRule(qint64 id, const QString& rule) {
	bool done = false;
	guarded([&] {
		done = library_.set_playlist_rule(id, rule.toStdString());
		if (done) reloadPlaylists();
	});
	return done;
}

qint64 LibraryStore::newPlaylist(const QString& name) {
	qint64 id = 0;
	guarded([&] {
		id = library_.add_playlist(name.toStdString());
		reloadPlaylists();
	});
	return id;
}

bool LibraryStore::renamePlaylist(qint64 id, const QString& name) {
	bool renamed = false;
	guarded([&] {
		renamed = library_.rename_playlist(id, name.toStdString());
		reloadPlaylists();
	});
	return renamed;
}

void LibraryStore::removePlaylist(qint64 id) {
	guarded([&] {
		library_.remove_playlist(id);                    // not one found in a folder: it goes with its file
		PlaylistRow still;
		if (open_playlist_ == id && !library_.playlist(id, still)) openPlaylist(0);       // nothing is open any more
		reloadPlaylists();
	});
}

namespace {

std::vector<PlaylistAddition> additions_of(const std::vector<QueueItem>& items) {
	std::vector<PlaylistAddition> what;
	for (const QueueItem& q : items) {
		PlaylistAddition a;
		a.track = q.library_track;
		a.ref = q.ref;
		a.title = q.title;
		a.artist = q.artist;
		a.album = q.album;
		a.seconds = q.seconds;
		what.push_back(std::move(a));
	}
	return what;
}

std::vector<PlaylistAddition> additions_of(const QVariantList& tracks) {
	std::vector<PlaylistAddition> what;
	for (const QVariant& t : tracks) {
		PlaylistAddition a;
		a.track = t.toLongLong();
		if (a.track != 0) what.push_back(a);
	}
	return what;
}

}  // namespace

// What is in the playlist already, left out where asked; how many of `what` were there.
int LibraryStore::addToPlaylist(qint64 id, std::vector<PlaylistAddition> what, bool leave_out_there) {
	int there = 0;
	guarded([&] {
		const std::vector<bool> in = library_.in_playlist_already(id, what);
		there = (int)std::count(in.begin(), in.end(), true);
		if (leave_out_there && there > 0) {
			std::vector<PlaylistAddition> left;
			for (size_t i = 0; i < what.size(); ++i)
				if (!in[i]) left.push_back(std::move(what[i]));
			what = std::move(left);
		}
		library_.add_to_playlist(id, what);
		reloadPlaylists();
	});
	return there;
}

std::vector<PlaylistAddition> LibraryStore::albumAdditions(qint64 album) {
	std::vector<PlaylistAddition> what;
	guarded([&] {
		for (const TrackRow& t : library_.album_tracks(album)) {
			PlaylistAddition a;
			a.track = t.id;
			what.push_back(a);
		}
	});
	return what;
}

void LibraryStore::addTracksToPlaylist(qint64 id, const QVariantList& tracks, bool leaveOutThere) { addToPlaylist(id, additions_of(tracks), leaveOutThere); }
void LibraryStore::addAlbumToPlaylist(qint64 id, qint64 album, bool leaveOutThere) { addToPlaylist(id, albumAdditions(album), leaveOutThere); }
int LibraryStore::addItemsToPlaylist(qint64 id, const std::vector<QueueItem>& items, bool leave_out_there) {
	return addToPlaylist(id, additions_of(items), leave_out_there);
}

QVariantMap LibraryStore::alreadyInPlaylist(qint64 id, const QVariantList& tracks, qint64 album) {
	const std::vector<PlaylistAddition> what = album != 0 ? albumAdditions(album) : additions_of(tracks);
	return {{QStringLiteral("there"), countInPlaylist(id, what)}, {QStringLiteral("of"), (int)what.size()}};
}
int LibraryStore::itemsInPlaylist(qint64 id, const std::vector<QueueItem>& items) { return countInPlaylist(id, additions_of(items)); }
int LibraryStore::countInPlaylist(qint64 id, const std::vector<PlaylistAddition>& what) {
	int there = 0;
	guarded([&] {
		const std::vector<bool> in = library_.in_playlist_already(id, what);
		there = (int)std::count(in.begin(), in.end(), true);
	});
	return there;
}

// --- The listener's own notes ---

QString LibraryStore::trackNote(qint64 track) {
	QString note;
	guarded([&] { note = text(library_.track_note(track)); });
	return note;
}

QString LibraryStore::albumNote(qint64 album) {
	QString note;
	guarded([&] { note = text(library_.album_note(album)); });
	return note;
}

void LibraryStore::setTrackNote(qint64 track, const QString& note) {
	guarded([&] {
		library_.set_track_note(track, note.toStdString());
		const QString kept = text(library_.track_note(track));
		for (RowModel* list : trackLists())
			for (int row = 0; row < list->count(); ++row)
				if (list->value(row, QStringLiteral("trackId")).toLongLong() == track) list->set(row, QStringLiteral("note"), kept);
		emit notesChanged();
	});
}

void LibraryStore::setAlbumNote(qint64 album, const QString& note) {
	guarded([&] {
		library_.set_album_note(album, note.toStdString());
		if (album_.value(QStringLiteral("albumId")).toLongLong() == album) {
			album_[QStringLiteral("note")] = text(library_.album_note(album));
			emit albumChanged();
		}
		emit notesChanged();
	});
}

void LibraryStore::removeFromPlaylist(qint64 id, int row) {
	guarded([&] {
		library_.remove_from_playlist(id, row);
		reloadPlaylists();
	});
}

void LibraryStore::removeFromPlaylistAt(qint64 id, const QVariantList& rows) {
	std::vector<int> at;
	for (const QVariant& r : rows)
		if (const int row = r.toInt(); row >= 0) at.push_back(row);
	if (at.empty()) return;
	std::sort(at.begin(), at.end());
	at.erase(std::unique(at.begin(), at.end()), at.end());
	guarded([&] {
		// From the end, a stretch of rows side by side at a time, so that the places before still hold.
		Library::Together change(library_);
		for (size_t end = at.size(); end > 0;) {
			size_t first = end - 1;
			while (first > 0 && at[first - 1] == at[first] - 1) --first;
			library_.remove_from_playlist(id, at[first], (int)(end - first));
			end = first;
		}
		change.done();
		reloadPlaylists();
	});
}

void LibraryStore::moveInPlaylist(qint64 id, int from, int to) {
	guarded([&] {
		library_.move_in_playlist(id, from, to);
		reloadPlaylists();
	});
}

qint64 LibraryStore::importPlaylist(const QUrl& file) {
	qint64 id = 0;
	guarded([&] {
		PlaylistImport in;
		std::string error;
		if (!import_playlist(library_, (file.isLocalFile() ? file.toLocalFile() : file.toString()).toStdString(), "", in, &error)) {
			say(text(error));
			return;
		}
		id = in.playlist;
		QString said;
		if (in.not_there > 0) said = tr("%n file(s) the playlist names are not there.", "", in.not_there);
		if (in.passed_over > 0)
			said += (said.isEmpty() ? QString() : QStringLiteral(" ")) + tr("%n line(s) name something that is not a file.", "", in.passed_over);
		if (!said.isEmpty()) say(tr("\"%1\" was taken in.").arg(text(in.name)) + QLatin1Char(' ') + said);
		reloadPlaylists();
	});
	return id;
}

qint64 LibraryStore::copyPlaylist(qint64 id) {
	qint64 copy = 0;
	guarded([&] {
		copy = library_.copy_playlist(id, "");
		reloadPlaylists();
	});
	return copy;
}

void LibraryStore::showPlaylistFile(qint64 id) {
	guarded([&] {
		PlaylistRow p;
		if (!library_.playlist(id, p) || !p.found) return;
		const QString file = text(p.file);
		if (!QFileInfo::exists(file)) {
			say(tr("The file is not there (any more): %1").arg(QDir::toNativeSeparators(file)));
			return;
		}
		show_in_file_manager(file, false);
	});
}

bool LibraryStore::exportPlaylist(qint64 id, const QUrl& file) {
	bool done = false;
	guarded([&] {
		std::string error;
		done = export_playlist(library_, id, (file.isLocalFile() ? file.toLocalFile() : file.toString()).toStdString(), &error);
		if (!error.empty()) say(text(error));
	});
	return done;
}

std::vector<QueueItem> LibraryStore::playlistItems(qint64 playlist, int* first_row, qint64 entry) {
	std::vector<QueueItem> items;
	guarded([&] {
		// A playlist that keeps itself is played as its page shows it, though it would find something else
		// now ("order by random" is another order every day): the entry clicked is the one that is heard.
		if (first_row && entry != 0 && playlist == open_playlist_ && playlist_.value("smart").toBool()) {
			const int at = playlist_entries_.value(*first_row, "entryId").toLongLong() == entry ? *first_row : -1;
			if (at >= 0) {
				std::vector<int64_t> ids;
				for (const QVariant& id : playlist_entries_.values("trackId")) ids.push_back(id.toLongLong());
				std::vector<TrackRow> rows = library_.tracks(ids);
				bool there = false;
				for (const TrackRow& t : rows) {
					if (t.id == ids[(size_t)at]) {
						*first_row = (int)items.size();
						there = true;
					}
					items.push_back(item(t));
				}
				if (there) return;
				items.clear();
			}
		}
		// `first_row` comes in as a row of the playlist and goes out as the place of that entry
		// among those that can be played (or of the next one that can).
		const int wanted = first_row ? *first_row : 0;
		int row = 0;
		bool by_entry = false;             // found by its number, which goes before its row
		for (const PlaylistEntry& e : library_.playlist_entries(playlist)) {
			if (first_row && (entry != 0 && e.id == entry ? !by_entry : row == wanted && !by_entry)) {
				*first_row = (int)items.size();
				by_entry = e.id == entry;
			}
			++row;
			if (!e.there) continue;
			QueueItem q = item(e.track);
			if (!e.in_library) q.library_track = 0;
			items.push_back(std::move(q));
		}
		if (first_row && *first_row >= (int)items.size()) *first_row = 0;
	});
	return items;
}


// Each pushed page owns a result model. Browsing a year or genre never alters the
// filters or selection of the Tracks page underneath it.
RowModel* LibraryStore::relatedTracks(const QString& kind, const QString& value) {
	auto* model = new RowModel(kTrackRoles);
	related_.removeIf([](const QPointer<RowModel>& gone) { return gone.isNull(); });
	related_.push_back(model);
	readRelated(model, kind, value);
	return model;
}

QList<RowModel*> LibraryStore::trackLists() {
	QList<RowModel*> lists{&tracks_, &album_tracks_, &found_tracks_, &folder_tracks_, &rule_tracks_};
	for (const QPointer<RowModel>& list : related_)
		if (list) lists.push_back(list);
	return lists;
}

void LibraryStore::readRelated(RowModel* list, const QString& kind, const QString& value) {
	if (!list) return;
	guarded([&] {
		std::string rule;
		if (kind == "year" && value.toInt() > 0) rule = "year = " + std::to_string(value.toInt());
		else if ((kind == "genre" || kind == "artist") && !value.isEmpty()) rule = kind.toStdString() + " is " + rule_text(value.toStdString());
		else if (kind == "credited" && !value.isEmpty()) {
			const std::string who = rule_text(value.toStdString());
			rule = "conductor is " + who + " or lyricist is " + who + " or performer is " + who;
		}
		else return;
		TrackQuery query;
		if (!parse_query(rule, QDateTime::currentSecsSinceEpoch(), query)) return;
		QVector<QVariantList> rows;
		for (const TrackRow& t : library_.tracks_where(query)) rows.push_back(trackRow(t, false));
		list->update(std::move(rows));
	});
}

QVariantMap LibraryStore::personPage(qint64 person) {
	QVariantMap out;
	guarded([&] {
		const QString name = text(library_.person_name(person));
		if (name.isEmpty()) return;
		const char* page = library_.credited(person, Role::AlbumArtist) ? "albums"
		                   : library_.credited(person, Role::Artist)    ? "artist"
		                   : library_.credited(person, Role::Composer)  ? "composer"
		                                                                : "credited";
		out = {{"page", QLatin1String(page)}, {"name", name}};
	});
	return out;
}

QVariantMap LibraryStore::trackLinks(qint64 track) {
	QVariantMap links;
	guarded([&] {
		TrackRow row;
		if (!library_.track(track, row)) return;
		QStringList artists, genres;
		for (const auto& name : library_.people_of(track, Role::Artist)) artists << text(name);
		for (const auto& name : library_.genres_of(track)) genres << text(name);
		links = {{"album", (qint64)row.album_id}, {"artists", artists}, {"genres", genres}, {"year", text(row.date).left(4).toInt()}};
	});
	return links;
}

void LibraryStore::openAlbum(qint64 id) {
	guarded([&] {
		const bool same = id == open_album_;             // the album that is open, read anew: its list stays where it is
		open_album_ = id;
		AlbumRow a;
		QVector<QVariantList> rows;
		album_.clear();
		if (library_.album(id, a)) {
			const std::vector<TrackRow> tracks = library_.album_tracks(id, true);
			int disc = -1;
			bool other_forms = false, formats = false;
			std::string first_format;
			QStringList genres;
			for (const TrackRow& t : tracks) {
				if (t.alternate) {
					other_forms = true;
					continue;
				}
				for (const auto& g : library_.genres_of(t.id)) {
					const QString genre = text(g);
					if (!genres.contains(genre)) genres << genre;
				}
				rows.push_back(trackRow(t, a.discs > 1 && t.disc != disc && t.disc > 0));
				disc = t.disc;
				const std::string label = t.format_label();
				if (rows.size() == 1) first_format = label;
				else if (label != first_format) formats = true;
			}
			QVariantList booklets;
			booklets_.clear();
			for (const std::string& b : library_.booklets_of(id)) {
				const QString path = text(b);
				booklets_ << path;
				booklets << QVariantMap{{"path", path}, {"name", QFileInfo(path).completeBaseName()}};
			}
			album_ = {{"albumId", (qint64)a.id},     {"title", text(a.title)},       {"artist", text(a.artist)},   {"year", a.year},
			          {"format", text(a.format)},    {"tracks", a.tracks},           {"discs", a.discs},           {"duration", timeText(a.seconds)},
			          {"cover", cover_url(a)},       {"otherForm", other_forms},     {"channels", a.channels},     {"label", text(a.label)},
			          {"genres", genres}, {"formats", formats},      // its tracks are not all of one kind and quality: each row says its own
			          {"booklets", booklets}, {"note", text(library_.album_note(a.id))}};
		}
		if (same) album_tracks_.update(std::move(rows));
		else album_tracks_.reset(std::move(rows));
		emit albumChanged();
	});
}

void LibraryStore::showArtist(qint64 person) {
	guarded([&] {
		const bool same = person == shown_artist_;
		shown_artist_ = person;
		artist_name_.clear();
		for (const PersonRow& p : library_.people(Role::AlbumArtist))
			if (p.id == person) artist_name_ = text(p.name), artist_tracks_ = int(p.tracks);
		AlbumQuery by;
		by.person = person;
		by.order = AlbumQuery::Order::Year;
		QVector<QVariantList> rows;
		for (const AlbumRow& a : library_.albums(by)) rows.push_back(albumRow(a));
		if (same) artist_albums_.update(std::move(rows));
		else artist_albums_.reset(std::move(rows));
		emit artistChanged();
	});
}

void LibraryStore::showComposer(qint64 person) {
	guarded([&] {
		const bool same = person == shown_composer_;
		shown_composer_ = person;
		fillComposerWorks(same);
	});
}

void LibraryStore::reloadComposers() {
	composers_.update(person_rows(every_composer_ ? library_.people(Role::Composer) : library_.classical_composers()));
}

void LibraryStore::setEveryComposer(bool every) {
	if (every == every_composer_) return;
	every_composer_ = every;
	guarded([&] { reloadComposers(); });
	emit everyComposerChanged();
}

void LibraryStore::fillComposerWorks(bool same) {
	composer_name_.clear();
	for (int i = 0; i < composers_.count(); ++i)
		if (composers_.value(i, "personId").toLongLong() == shown_composer_) composer_name_ = composers_.value(i, "name").toString();
	if (composer_name_.isEmpty())     // one the list does not show (a writer of songs while it shows the classical ones)
		for (const PersonRow& p : library_.people(Role::Composer))
			if (p.id == shown_composer_) composer_name_ = text(p.name);
	QVector<QVariantList> rows;
	for (const WorkRow& w : library_.works_of(shown_composer_))
		for (const WorkRecording& r : w.recordings) {
			QVariantList tracks;
			for (int64_t id : r.tracks) tracks.push_back((qint64)id);
			rows.push_back({text(w.title) + QLatin1Char('|') + QString::number(r.album), text(w.title), (qint64)r.album, text(r.album_title), text(r.performers), r.year, tracks,
			                (int)r.tracks.size(), r.seconds});
		}
	if (same) composer_works_.update(std::move(rows));
	else composer_works_.reset(std::move(rows));
	emit composerChanged();
}

// Called on the first keystroke, before the pause that starts another query.
// A scan finishing in that pause must not restart the previous search either.
void LibraryStore::cancelSearch() {
	++search_request_;
	search_pool_.clear();
	searching_ = false;
	last_search_.clear();
}

void LibraryStore::search(const QString& words) {
	const auto request = ++search_request_;
	last_search_ = words;
	++searches_;
	search_pool_.clear();
	if (file_ == ":memory:") {
		guarded([&] { showSearch(library_.search(words.toStdString(), 60), words); });
		return;
	}
	searching_ = true;
	search_pool_.start([this, request, words, file = file_] {
		SearchResult found;
		QString error;
		try {
			// Opened at the first search and kept: what one search read of the file is there for the next.
			if (!search_reader_) search_reader_ = std::make_unique<Library>(file);
			found = search_reader_->search(words.toStdString(), 60);
		} catch (const std::exception& e) {
			error = QString::fromUtf8(e.what());
		}
		QMetaObject::invokeMethod(this, [this, request, words, error, found = std::move(found)] {
			if (request != search_request_) return;
			searching_ = false;
			if (!error.isEmpty()) say(error);
			else showSearch(found, words);
		}, Qt::QueuedConnection);
	});
}

void LibraryStore::showSearch(const SearchResult& found, const QString& words) {
	// Found again for the same words (the library was read anew, by a scan every two seconds): the lists stay
	// where they are.
	const bool same = words == searched_;
	searched_ = words;
	const auto show = [same](RowModel& list, QVector<QVariantList> rows) {
		if (same) list.update(std::move(rows));
		else list.reset(std::move(rows));
	};
	QVector<QVariantList> rows;
	for (const PersonRow& p : found.people) rows.push_back({(qint64)p.id, text(p.name), p.albums, p.tracks});
	show(found_artists_, std::move(rows));
	rows.clear();
	for (const AlbumRow& a : found.albums) rows.push_back(albumRow(a));
	show(found_albums_, std::move(rows));
	rows.clear();
	for (const TrackRow& t : found.tracks) rows.push_back(trackRow(t, false));
	show(found_tracks_, std::move(rows));
}

QStringList LibraryStore::folders() {
	QStringList out;
	guarded([&] {
		for (const Library::Root& r : library_.roots()) out.push_back(text(r.path));
	});
	return out;
}

void LibraryStore::addFolder(const QUrl& folder) {
	guarded([&] {
		const QString path = QDir(folder.isLocalFile() ? folder.toLocalFile() : folder.toString()).canonicalPath();
		if (path.isEmpty()) return;
		library_.add_root(path.toStdString());
		emit foldersChanged();
		watchRoots();
		rescan();
	});
}

void LibraryStore::removeFolder(const QString& folder) {
	guarded([&] {
		if (scanning_) return;
		for (const Library::Root& r : library_.roots())
			if (text(r.path) == folder) library_.remove_root(r.id);
		if (measuring_) measure_anew_ = true;
		watchRoots();
		reload();
	});
}

int LibraryStore::tracksUnder(const QString& folder) {
	int n = 0;
	guarded([&] {
		for (const Library::Root& r : library_.roots())
			if (text(r.path) == folder) n = (int)library_.tracks_in_root(r.id);
	});
	return n;
}

void LibraryStore::rescan() {
	if (scanning_) {
		scan_again_ = true;                              // what changed just now may be behind the scan already
		return;
	}
	if (scan_thread_.joinable()) scan_thread_.join();
	scanning_ = true;
	scan_again_ = false;
	scan_text_ = tr("Looking through the folders");
	scan_progress_ = -1;
	emit scanChanged();
	stop_scan_ = false;
	// The scan has its own connection to the library file; this one goes on answering the window.
	const bool all = albums_view_.isEmpty(), every = every_composer_, browsing = starting_ || !browse_choices_.isEmpty();
	const QString rule = viewRule(QStringLiteral("tracks"));
	scan_thread_ = std::thread([this, all, every, browsing, before = reload_number_, rule, wanted = tracks_wanted_,
	                            revision = tracks_revision_, previous = tracks_.snapshot()] {
		std::unique_ptr<ScanView> prepared;
		QString outcome;
		int shares = 0;
		QVector<QPair<QString, QString>> unreachable;
		QStringList unseen;
		bool looked = false;
		try {
			// First the watch, then the look: nothing can change unseen between the two.
			if (watch_) watch_->wait_until_watching();
			Library library(file_);
			// Asked here, not in the window's thread: a share that does not answer holds up whoever asks.
			for (const Library::Root& r : library.roots())
				if (on_network_share(r.path)) ++shares;
			ScanOptions options;
			options.cancelled = [this] { return stop_scan_.load(); };
			// What a long scan has so far is shown while it reads on.
			options.step = [this] { QMetaObject::invokeMethod(this, [this] { reload(); }, Qt::QueuedConnection); };
			auto last = std::chrono::steady_clock::now() - std::chrono::seconds(1);
			options.progress = [this, &last](const ScanProgress& p) {
				const auto now = std::chrono::steady_clock::now();
				if (now - last < std::chrono::milliseconds(150)) return;
				last = now;
				QString said;
				const double part = p.stage == ScanProgress::Stage::Reading && p.to_read > 0 ? std::min(1.0, (double)p.read / (double)p.to_read) : -1;
				if (p.stage == ScanProgress::Stage::Listing) said = tr("Looking through the folders: %n file(s)", "", (int)p.found);
				else if (p.stage == ScanProgress::Stage::Reading) said = tr("Reading %1 of %n new or changed file(s)", "", (int)p.to_read).arg(p.read);
				else said = tr("Putting the albums together");
				QMetaObject::invokeMethod(this, [this, said, part] {
					if (!scanning_) return;              // a late word of a scan that has ended
					scan_text_ = said;
					scan_progress_ = part;
					emit scanChanged();
				}, Qt::QueuedConnection);
			};
			const ScanResult r = scan(library, options);
			library.tidy();
			outcome = tr("%n file(s): %1 new, %2 changed, %3 moved, %4 gone", "", (int)r.found).arg(r.added).arg(r.changed).arg(r.moved).arg(r.missing);
			for (const auto& [folder, why] : r.skipped_roots) {
				outcome += QStringLiteral("\n%1: %2").arg(text(folder), text(why));
				unreachable.push_back({text(folder), text(why)});
			}
			for (const std::string& folder : r.unlisted) {
				outcome += QLatin1Char('\n') + tr("%1: this folder could not be read, so the music the library knows in it is left as it was").arg(text(folder));
				unreachable.push_back({text(folder), tr("this folder could not be read, so the music the library knows in it is left as it was")});
			}
			for (const std::string& file : r.unseen) {
				outcome += QLatin1Char('\n') + tr("%1: this file could not be looked at, so what the library knows of it is left as it was").arg(text(file));
				unseen << text(file);
			}
			for (const std::string& name : r.nameless)
				outcome += QLatin1Char('\n') + tr("%1: left out, because part of its name is not a letter. Give it another name to have it in the library.").arg(text(name));
			looked = !r.cancelled;
			if (looked && !stop_scan_) prepared = std::make_unique<ScanView>(library, all, every, browsing);
			if (prepared && wanted && !stop_scan_) {
				// Compare against the implicitly shared snapshot off the UI thread.
				// A later rating or view change invalidates this comparison.
				prepared->tracks_revision = revision;
				auto table = std::make_unique<TrackTable>(library, rule);
				if (table->rows == previous) {
					table->unchanged = true;
					table->rows.clear();
				}
				prepared->tracks = std::move(table);
			}
			if (!r.unreadable.empty()) outcome += QLatin1Char('\n') + tr("%n file(s) could not be read", "", (int)r.unreadable.size());
		} catch (const std::exception& e) {
			outcome = QString::fromUtf8(e.what());
		}
		QMetaObject::invokeMethod(this, [this, outcome, shares, unreachable, unseen, looked, before, prepared = std::move(prepared)] {
			scanning_ = false;
			shares_ = shares;
			if (looked) unreachable_ = unreachable, unseen_ = unseen;
			if (shares_ > 0 && look_at_shares_ && !stop_scan_) share_look_.start();
			else share_look_.stop();
			scan_text_ = outcome;
			scan_progress_ = -1;
			emit scanChanged();
			// A correction, another reload or a partial scan result may have
			// changed the library in the meantime. Prefer current data then.
			reload(before == reload_number_ ? prepared.get() : nullptr);
			if (scan_again_ && !stop_scan_) rescan();
			else if (keep_measured_ && !stop_scan_ && !stop_measure_) measure(false);           // what the scan found new is measured
			else sayLoudness();
			giveMemoryBackSoon();
		}, Qt::QueuedConnection);
	});
}

// A look through a hundred thousand files leaves over 100 MiB behind in the C library, free but not
// given back to the system (glibc keeps what lies between things still in use; other systems'
// libraries see to that themselves). Asked to, it gives that back: a moment after a scan, when
// its threads and the lists it replaced are gone, and not in the window's thread.
void LibraryStore::giveMemoryBackSoon() {
#ifdef __GLIBC__
	QTimer::singleShot(2000, this, [] { QThreadPool::globalInstance()->start([] { malloc_trim(0); }); });
#endif
}

std::vector<QueueItem> LibraryStore::albumItems(qint64 album, bool other_form) {
	std::vector<QueueItem> items;
	guarded([&] {
		const std::vector<TrackRow> all = library_.album_tracks(album, true);
		const bool has_other = std::any_of(all.begin(), all.end(), [](const TrackRow& t) { return t.alternate; });
		for (const TrackRow& t : all)
			if (t.alternate == (other_form && has_other)) items.push_back(item(t));
	});
	return items;
}

std::vector<QueueItem> LibraryStore::albumsItems(const QString& which, std::vector<size_t>* starts) {
	std::vector<QueueItem> items;
	guarded([&] {
		const RowModel& shown = which == QLatin1String("artist") ? artist_albums_ : albums_;
		std::vector<int64_t> ids;
		for (int i = 0; i < shown.count(); ++i) ids.push_back(shown.value(i, "albumId").toLongLong());
		if (ids.empty()) return;
		// One question for all of them; then in the order the page shows the albums in.
		std::vector<TrackRow> rows = library_.tracks_of_albums(which == QLatin1String("artist") ? ids : std::vector<int64_t>{});
		std::unordered_map<int64_t, std::pair<size_t, size_t>> where;         // of each album: from which row, how many
		for (size_t i = 0; i < rows.size(); ++i) {
			auto at = where.try_emplace(rows[i].album_id, i, 0).first;
			++at->second.second;
		}
		items.reserve(rows.size());
		for (const int64_t id : ids) {
			const auto at = where.find(id);
			if (at == where.end()) continue;
			if (starts) starts->push_back(items.size());
			for (size_t i = at->second.first; i < at->second.first + at->second.second; ++i) items.push_back(item(rows[i]));
		}
	});
	return items;
}

// --- For the remote control ---

namespace {

QJsonObject album_for_remote(const AlbumRow& a) {
	return {{"id", (qint64)a.id}, {"title", text(a.title)}, {"artist", text(a.artist)}, {"year", a.year}, {"format", text(a.format)}, {"tracks", a.tracks}, {"picture", !a.cover.empty() || a.cover_embedded}};
}

QJsonObject track_for_remote(const TrackRow& t) {
	return {{"id", (qint64)t.id}, {"album", (qint64)t.album_id}, {"disc", t.disc}, {"number", t.track}, {"title", text(t.title)}, {"artist", text(!t.artist.empty() ? t.artist : t.album_artist)},
	        {"albumTitle", text(t.album)}, {"seconds", t.seconds}};
}

}  // namespace

QJsonObject LibraryStore::remoteAlbums(int from, int count) {
	// The albums as the window lists them, a stretch at a time.
	QJsonArray list;
	from = std::clamp(from, 0, (int)albums_.count());           // (a start beyond the end would overflow the sum below)
	for (int i = from; i < std::min(albums_.count(), from + count); ++i)
		list.push_back(QJsonObject{{"id", albums_.value(i, "albumId").toLongLong()}, {"title", albums_.value(i, "title").toString()}, {"artist", albums_.value(i, "artist").toString()},
		                           {"year", albums_.value(i, "year").toInt()}, {"format", albums_.value(i, "format").toString()}, {"picture", !albums_.value(i, "cover").toString().isEmpty()}});
	return {{"from", from}, {"total", albums_.count()}, {"albums", list}};
}

QJsonObject LibraryStore::remoteAlbum(qint64 id) {
	QJsonObject out;
	guarded([&] {
		AlbumRow a;
		if (!library_.album(id, a)) return;
		out = album_for_remote(a);
		QJsonArray tracks;
		for (const TrackRow& t : library_.album_tracks(id)) tracks.push_back(track_for_remote(t));
		out["list"] = tracks;
	});
	return out;
}

QJsonObject LibraryStore::remotePlaylists() {
	QJsonArray list;
	for (int i = 0; i < playlists_.count(); ++i)
		list.push_back(QJsonObject{{"id", playlists_.value(i, "playlistId").toLongLong()}, {"name", playlists_.value(i, "name").toString()},
		                           {"entries", playlists_.value(i, "entries").toInt()}, {"seconds", playlists_.value(i, "seconds").toDouble()},
		                           {"smart", playlists_.value(i, "smart").toBool()}});
	return {{"playlists", list}};
}

bool LibraryStore::hasPlaylist(qint64 playlist) const {
	for (int i = 0; i < playlists_.count(); ++i)
		if (playlists_.value(i, "playlistId").toLongLong() == playlist) return true;
	return false;
}

QJsonObject LibraryStore::remotePlaylist(qint64 playlist) {
	QJsonObject out;
	for (int i = 0; i < playlists_.count(); ++i)
		if (playlists_.value(i, "playlistId").toLongLong() == playlist)
			out = QJsonObject{{"id", playlist}, {"name", playlists_.value(i, "name").toString()}, {"smart", playlists_.value(i, "smart").toBool()}};
	if (out.isEmpty()) return out;
	guarded([&] {
		// A playlist that keeps itself may find a whole library: the phone is given a stretch of it.
		constexpr int kMost = 500;
		const std::vector<PlaylistEntry> entries = library_.playlist_entries(playlist);
		QJsonArray list;
		for (size_t i = 0; i < entries.size() && i < (size_t)kMost; ++i) {
			const TrackRow& t = entries[i].track;
			list.push_back(QJsonObject{{"entry", (qint64)entries[i].id}, {"title", text(t.title)}, {"artist", text(!t.artist.empty() ? t.artist : t.album_artist)}, {"albumTitle", text(t.album)},
			                           {"album", entries[i].in_library ? (qint64)t.album_id : 0}, {"seconds", t.seconds}, {"there", entries[i].there}});
		}
		out["total"] = (int)entries.size();
		out["list"] = list;
	});
	return out;
}

QJsonObject LibraryStore::remoteArtists() {
	QJsonArray list;
	for (int i = 0; i < artists_.count(); ++i)
		list.push_back(QJsonObject{{"id", artists_.value(i, "personId").toLongLong()}, {"name", artists_.value(i, "name").toString()}, {"albums", artists_.value(i, "albums").toInt()}});
	return {{"artists", list}};
}

QJsonObject LibraryStore::remoteArtist(qint64 person) {
	QJsonObject out;
	guarded([&] {
		out["name"] = text(library_.person_name(person));
		AlbumQuery by;
		by.person = person;
		by.order = AlbumQuery::Order::Year;
		// Somebody the search finds who has no album of their own: the albums with a track of theirs.
		for (const Role role : {Role::AlbumArtist, Role::Artist, Role::Composer, Role::Conductor, Role::Lyricist, Role::Performer}) {
			by.role = role;
			if (library_.credited(person, role)) break;
		}
		QJsonArray albums;
		for (const AlbumRow& a : library_.albums(by)) albums.push_back(album_for_remote(a));
		out["albums"] = albums;
	});
	return out;
}

QJsonObject LibraryStore::remoteSearch(const QString& words) {
	QJsonObject out;
	guarded([&] {
		if (words.trimmed().isEmpty()) return;
		const SearchResult found = library_.search(words.toStdString(), 40);
		QJsonArray artists, albums, tracks;
		for (const PersonRow& p : found.people) artists.push_back(QJsonObject{{"id", (qint64)p.id}, {"name", text(p.name)}, {"albums", p.albums}});
		for (const AlbumRow& a : found.albums) albums.push_back(album_for_remote(a));
		for (const TrackRow& t : found.tracks) tracks.push_back(track_for_remote(t));
		out = {{"artists", artists}, {"albums", albums}, {"tracks", tracks}};
	});
	return out;
}

std::vector<QueueItem> LibraryStore::trackItems(const QList<qint64>& tracks) {
	std::vector<QueueItem> items;
	guarded([&] {
		// A few are asked for one by one; many (a queue of last time) in a few questions.
		if (tracks.size() < 50) {
			for (const qint64 id : tracks) {
				TrackRow t;
				if (library_.track(id, t)) items.push_back(item(t));
			}
			return;
		}
		std::vector<int64_t> ids(tracks.begin(), tracks.end());
		std::sort(ids.begin(), ids.end());
		ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
		std::unordered_map<int64_t, TrackRow> rows;
		for (TrackRow& row : library_.tracks(ids)) {
			const int64_t id = row.id;
			rows.emplace(id, std::move(row));
		}
		items.reserve((size_t)tracks.size());
		for (const qint64 id : tracks)
			if (const auto row = rows.find(id); row != rows.end()) items.push_back(item(row->second));
	});
	return items;
}

QVariantMap LibraryStore::albumNames(qint64 album) {
	QVariantMap out;
	guarded([&] {
		AlbumRow a;
		if (!library_.album(album, a)) return;
		QVariantList rows;
		QString album_artist, date, genre;
		bool first = true;
		// Several names stand as they are typed, divided by ";"; one name as the library shows it.
		const auto names = [&](const std::vector<std::string>& several, const std::string& line) {
			if (several.size() < 2) return text(line);
			QStringList all;
			for (const std::string& one : several) all.push_back(text(one));
			return all.join(QStringLiteral("; "));
		};
		for (const TrackRow& t : library_.album_tracks(album, false)) {
			if (first) {
				// What the whole album shares is read off its first track.
				album_artist = names(library_.people_of(t.id, Role::AlbumArtist), t.album_artist);
				date = text(t.date);
				genre = names(library_.genres_of(t.id), {});
				if (genre.isEmpty() && !library_.genres_of(t.id).empty()) genre = text(library_.genres_of(t.id)[0]);
				first = false;
			}
			rows.push_back(QVariantMap{{"trackId", (qint64)t.id}, {"track", t.track}, {"disc", t.disc}, {"title", text(t.title)},
			                           {"artist", names(library_.people_of(t.id, Role::Artist), t.artist)}});
		}
		out = {{"albumId", (qint64)a.id}, {"album", text(a.title)}, {"albumartist", album_artist.isEmpty() ? text(a.artist) : album_artist}, {"date", date},
		       {"genre", genre}, {"corrected", library_.corrected_in_album(album)}, {"tracks", rows}};
	});
	return out;
}

void LibraryStore::correctAlbum(qint64 album, const QVariantMap& fields, const QVariantList& tracks) {
	guarded([&] {
		// Both forms of a disc that has two are the same music under the same names.
		const std::vector<TrackRow> all = library_.album_tracks(album, true);
		for (auto field = fields.begin(); field != fields.end(); ++field) library_.correct_album(album, field.key().toStdString(), field.value().toString().toStdString());
		for (const QVariant& entry : tracks) {
			const QVariantMap changed = entry.toMap();
			const int64_t id = changed.value("trackId").toLongLong();
			const auto listed = std::find_if(all.begin(), all.end(), [&](const TrackRow& t) { return t.id == id; });
			if (listed == all.end()) continue;
			for (const TrackRow& t : all) {
				if (t.id != id && !(t.alternate && t.path == listed->path && t.subtrack == listed->subtrack && listed->subtrack >= 0)) continue;
				for (const char* field : {"title", "artist", "track"})
					if (changed.contains(QLatin1String(field))) library_.correct(t.id, field, changed.value(QLatin1String(field)).toString().toStdString());
			}
		}
	});
	rescan();
}

void LibraryStore::uncorrectAlbum(qint64 album) {
	guarded([&] { library_.uncorrect_album(album); });
	rescan();
}

// --- Names into files ----------------------------------------------------------------------------------

namespace {

QVariantList kept_list(const NamesResult& r) {
	QVariantList kept;
	for (const auto& [path, why] : r.kept) kept.push_back(QVariantMap{{"file", QFileInfo(text(path)).fileName()}, {"path", text(path)}, {"why", text(why)}});
	return kept;
}

}  // namespace

QVariantMap LibraryStore::namesPlan(qint64 album) {
	QVariantMap out{{"files", 0}, {"already", 0}, {"kept", QVariantList()}};
	guarded([&] {
		const NamesResult plan = names_plan(library_, album);
		out = {{"files", (int)plan.written}, {"already", (int)plan.already}, {"kept", kept_list(plan)}};
	});
	return out;
}

// The same in a thread of its own (the files may lie on a disk that sleeps, or on a share that does not
// answer), said by namesPlanned().
void LibraryStore::lookAtNames(qint64 album) {
	if (writing_names_ || album <= 0) return;
	if (names_thread_.joinable()) names_thread_.join();
	writing_names_ = true;
	stop_names_ = false;
	names_write_text_ = tr("Looking at the files");
	emit namesWriteChanged();
	names_thread_ = std::thread([this, album] {
		NamesResult plan;
		QString failed;
		try {
			Library library(file_);
			plan = names_plan(library, album, 0, Written::Names, [this] { return stop_names_.load(); });
		} catch (const std::exception& e) {
			failed = QString::fromUtf8(e.what());
		}
		QMetaObject::invokeMethod(this, [this, album, plan, failed] {
			writing_names_ = false;
			emit namesWriteChanged();
			if (!failed.isEmpty()) say(failed);
			else if (!plan.cancelled) emit namesPlanned(album, {{"files", (int)plan.written}, {"already", (int)plan.already}, {"kept", kept_list(plan)}});
		}, Qt::QueuedConnection);
	});
}

void LibraryStore::stopWritingNames() { stop_names_ = true; }

void LibraryStore::waitForNames() {
	while (writing_names_) {
		if (names_thread_.joinable()) names_thread_.join();
		QCoreApplication::sendPostedEvents(this, QEvent::MetaCall);
	}
}

void LibraryStore::writeNames(qint64 album) {
	if (writing_names_ || album <= 0) return;
	if (names_thread_.joinable()) names_thread_.join();
	writing_names_ = true;
	stop_names_ = false;
	names_write_text_ = tr("Looking at the files");
	emit namesWriteChanged();
	// Like the scan: a connection of its own, and helper processes that do the work on the files.
	names_thread_ = std::thread([this, album] {
		NamesResult result;
		QString failed;
		try {
			Library library(file_);
			NamesOptions options;
			options.cancelled = [this] { return stop_names_.load(); };
			options.progress = [this](const NamesProgress& p) {
				if (p.files == 0) return;
				const QString said = p.done < p.files ? tr("Writing and checking file %1 of %2").arg(p.done + 1).arg(p.files) : tr("Written: %n file(s)", "", (int)p.files);
				QMetaObject::invokeMethod(this, [this, said] {
					names_write_text_ = said;
					emit namesWriteChanged();
				}, Qt::QueuedConnection);
			};
			result = write_library_names(library, album, 0, options);
		} catch (const std::exception& e) {
			failed = QString::fromUtf8(e.what());
		}
		QMetaObject::invokeMethod(this, [this, result, failed] {
			writing_names_ = false;
			names_write_text_.clear();
			emit namesWriteChanged();
			if (!failed.isEmpty()) say(failed);
			emit namesWritten((int)result.written, (int)result.already, kept_list(result), result.cancelled);
			// The files are read again: what they say now is what the library shows.
			rescan();
		}, Qt::QueuedConnection);
	});
}

// The library's ratings, or its loudness, into the files: looked at, then written, each in
// names_thread_ (the plan reads the files' tags, which for a library of many tracks takes a while).
QVariantMap& LibraryStore::write_state(Written what) { return what == Written::Loudness ? loudness_write_ : ratings_write_; }

void LibraryStore::write_state_changed(Written what) {
	if (what == Written::Loudness) emit loudnessWriteChanged();
	else emit ratingsWriteChanged();
}

void LibraryStore::planWriting(Written what) {
	if (writing_names_) return;
	if (names_thread_.joinable()) names_thread_.join();
	writing_names_ = true;
	stop_names_ = false;
	write_state(what) = {{"state", "looking"}};
	write_state_changed(what);
	emit namesWriteChanged();
	names_thread_ = std::thread([this, what] {
		NamesResult plan;
		QString failed;
		try {
			Library library(file_);
			plan = names_plan(library, 0, 0, what, [this] { return stop_names_.load(); });
		} catch (const std::exception& e) {
			failed = QString::fromUtf8(e.what());
		}
		QMetaObject::invokeMethod(this, [this, what, plan, failed] {
			writing_names_ = false;
			emit namesWriteChanged();
			if (!failed.isEmpty() || plan.cancelled) {
				write_state(what).clear();
				if (!failed.isEmpty()) say(failed);
			} else {
				write_state(what) = {{"state", "plan"}, {"files", (int)plan.written}, {"already", (int)plan.already}, {"kept", kept_list(plan)}};
			}
			write_state_changed(what);
		}, Qt::QueuedConnection);
	});
}

void LibraryStore::startWriting(Written what) {
	if (writing_names_ || write_state(what).value(QStringLiteral("state")).toString() != QStringLiteral("plan")) return;
	if (names_thread_.joinable()) names_thread_.join();
	writing_names_ = true;
	stop_names_ = false;
	write_state(what) = {{"state", "writing"}, {"text", tr("Looking at the files")}};
	write_state_changed(what);
	emit namesWriteChanged();
	names_thread_ = std::thread([this, what] {
		NamesResult result;
		QString failed;
		try {
			Library library(file_);
			NamesOptions options;
			options.what = what;
			options.cancelled = [this] { return stop_names_.load(); };
			options.progress = [this, what](const NamesProgress& p) {
				if (p.files == 0) return;
				const QString said = p.done < p.files ? tr("Writing and checking file %1 of %2").arg(p.done + 1).arg(p.files) : tr("Written: %n file(s)", "", (int)p.files);
				QMetaObject::invokeMethod(this, [this, what, said] {
					if (write_state(what).value(QStringLiteral("state")).toString() != QStringLiteral("writing")) return;
					write_state(what)[QStringLiteral("text")] = said;
					write_state_changed(what);
				}, Qt::QueuedConnection);
			};
			result = write_library_names(library, 0, 0, options);
		} catch (const std::exception& e) {
			failed = QString::fromUtf8(e.what());
		}
		QMetaObject::invokeMethod(this, [this, what, result, failed] {
			writing_names_ = false;
			emit namesWriteChanged();
			if (!failed.isEmpty()) say(failed);
			write_state(what) = {{"state", "done"}, {"files", (int)result.written}, {"already", (int)result.already}, {"kept", kept_list(result)}, {"cancelled", result.cancelled}};
			write_state_changed(what);
			// The files are read again: what they say now is what the library shows.
			rescan();
		}, Qt::QueuedConnection);
	});
}

void LibraryStore::planRatings() { planWriting(Written::Ratings); }
void LibraryStore::writeRatings() { startWriting(Written::Ratings); }
void LibraryStore::planLoudness() { planWriting(Written::Loudness); }
void LibraryStore::writeLoudness() { startWriting(Written::Loudness); }

void LibraryStore::forgetRatingsWrite() {
	if (writing_names_) return;
	ratings_write_.clear();
	emit ratingsWriteChanged();
}

void LibraryStore::forgetLoudnessWrite() {
	if (writing_names_) return;
	loudness_write_.clear();
	emit loudnessWriteChanged();
}

// --- Into files of another kind -----------------------------------------------------------------

QVariantList LibraryStore::convertKinds() const {
	QVariantList out;
	for (const EncodeKind& k : encode_kinds())
		out.push_back(QVariantMap{{"id", QString::fromUtf8(k.id)}, {"name", QString::fromUtf8(k.name)}, {"lossless", k.lossless}, {"can", can_encode(k.as)}});
	return out;
}

std::vector<int64_t> LibraryStore::convertTracks(const QVariantMap& what, QString* name) {
	std::vector<int64_t> ids;
	guarded([&] {
		if (const qint64 album = what.value(QStringLiteral("albumId")).toLongLong(); album > 0) {
			const std::vector<TrackRow> all = library_.album_tracks(album, true);
			const bool has_other = std::any_of(all.begin(), all.end(), [](const TrackRow& t) { return t.alternate; });
			const bool other = what.value(QStringLiteral("otherForm")).toBool() && has_other;
			for (const TrackRow& t : all)
				if (t.alternate == other) ids.push_back(t.id);
			AlbumRow row;
			if (name && library_.album(album, row)) *name = QString::fromStdString(row.title);
		} else if (const qint64 list = what.value(QStringLiteral("playlistId")).toLongLong(); list > 0) {
			for (const PlaylistEntry& e : library_.playlist_entries(list))
				if (e.in_library && e.track.id != 0) ids.push_back(e.track.id);
			PlaylistRow row;
			if (name && library_.playlist(list, row)) *name = QString::fromStdString(row.name);
		} else if (what.contains(QStringLiteral("tracks"))) {
			// Tracks chosen in a list: each once, in the list's order; made for nothing that a
			// folder could be kept in step with.
			std::unordered_set<int64_t> seen;
			for (const QVariant& t : what.value(QStringLiteral("tracks")).toList())
				if (const qint64 id = t.toLongLong(); id > 0 && seen.insert(id).second) ids.push_back(id);
			if (name) *name = tr("%n chosen track(s)", "", (int)ids.size());
		}
	});
	return ids;
}

QVariantMap LibraryStore::convertWhat(const QVariantMap& what) {
	QString name;
	const std::vector<int64_t> ids = convertTracks(what, &name);
	int lossy = 0;
	guarded([&] {
		for (const TrackRow& t : library_.tracks(ids))
			if (!t.lossless) ++lossy;
	});
	return {{"name", name}, {"tracks", (int)ids.size()}, {"lossy", lossy}};
}

namespace {

ConvertOptions convert_options(const QVariantMap& o) {
	ConvertOptions options;
	if (const EncodeKind* k = encode_kind(o.value(QStringLiteral("kind")).toString().toStdString())) options.as = k->as;
	options.kbps = (unsigned)std::clamp(o.value(QStringLiteral("kbps")).toInt(), 0, 1000);
	options.highest_rate = (uint32_t)std::clamp(o.value(QStringLiteral("rate")).toInt(), 0, 768000);
	const int bits = o.value(QStringLiteral("bits")).toInt();
	options.bits = bits == 16 || bits == 24 ? (unsigned)bits : 0;
	options.stereo = o.value(QStringLiteral("stereo")).toBool();
	return options;
}

// The music of a track as the library knows it, near enough to say what it becomes.
AudioFormat music_of(const TrackRow& t) {
	AudioFormat f;
	f.rate = (uint32_t)std::max(t.rate, 0);
	f.channels = (uint32_t)std::clamp(t.channels, 1, (int)kMaxChannels);
	if (t.bits == 1) {
		f.kind = SampleKind::DSD;
		f.bits = 1;
	} else if (t.lossless && t.bits > 0) {
		f.pcm = t.bits <= 16 ? PcmFormat::S16 : PcmFormat::S32;
		f.bits = (uint32_t)t.bits;
	} else {
		f.pcm = PcmFormat::F32;
		f.bits = 24;
	}
	return f;
}

}  // namespace

QStringList LibraryStore::convertBecomes(const QVariantMap& what, const QVariantMap& o) {
	const ConvertOptions options = convert_options(o);
	QStringList lines;
	guarded([&] {
		// Each kind of music there is once, in the order met.
		for (const TrackRow& t : library_.tracks(convertTracks(what))) {
			const AudioFormat music = music_of(t);
			if (music.rate == 0) continue;
			// A lossy file by its kind alone: its bit rate varies from file to file.
			QString from = QString::fromStdString(t.lossless || t.bits == 1 ? t.format_label() : t.format);
			if (t.channels > 2) from = tr("%1 in %n channel(s)", "", t.channels).arg(from);
			const AudioFormat made = converted_format(music, options);
			QString to = QString::fromStdString(converted_label(made, options));
			if (made.channels != music.channels) to = tr("%1, mixed down to stereo").arg(to);
			else if (made.channels > 2) to = tr("%1 in %n channel(s)", "", (int)made.channels).arg(to);
			const QString line = tr("%1 becomes %2").arg(from, to);
			if (!lines.contains(line)) lines << line;
		}
	});
	return lines;
}

ConvertJob LibraryStore::convertJob(const QVariantMap& what, const QVariantMap& o) {
	ConvertJob job;
	QString name;
	job.tracks = convertTracks(what, &name);
	// What the files are made for, so that the folder can be kept in step with it.
	QString owner;
	if (const qint64 album = what.value(QStringLiteral("albumId")).toLongLong(); album > 0)
		owner = QStringLiteral("album:%1%2").arg(album).arg(what.value(QStringLiteral("otherForm")).toBool() ? QStringLiteral(":other") : QString());
	else if (const qint64 list = what.value(QStringLiteral("playlistId")).toLongLong(); list > 0)
		owner = QStringLiteral("playlist:%1").arg(list);
	job.owners.assign(job.tracks.size(), owner.toStdString());
	const QString folder = o.value(QStringLiteral("folder")).toString();
	job.folder = (folder.startsWith(QStringLiteral("file:")) ? QUrl(folder).toLocalFile() : folder).toStdString();
	job.options = convert_options(o);
	job.replace = o.value(QStringLiteral("again")).toBool();
	job.in_step = o.value(QStringLiteral("inStep")).toBool() && !what.contains(QStringLiteral("tracks"));
	if (what.contains(QStringLiteral("playlistId"))) job.playlist = name.toStdString();
	return job;
}

QStringList LibraryStore::convertPlan(const QVariantMap& what, const QVariantMap& o) {
	const ConvertJob job = convertJob(what, o);
	std::error_code e;
	if (job.tracks.empty() || job.folder.empty() || !std::filesystem::is_directory(job.folder, e)) return {};
	ConvertPlan plan;
	guarded([&] { plan = convert_plan(library_, job); });
	return plan_lines(plan, job.replace);
}

// For each track a question to the library and four or five to the disk (convert_plan): seconds
// for a playlist of thousands on a slow disk or a share, at every click on a choice. So the page
// asks here, and the lines come in a thread of their own; one asked again since is not worked
// out, and its answer not taken.
void LibraryStore::lookAtConvertPlan(const QVariantMap& what, const QVariantMap& o) {
	const int asked = ++plan_asked_;
	ConvertJob job = convertJob(what, o);
	convert_planning_ = true;
	emit convertPlannedChanged();
	plan_pool_.start([this, asked, job = std::move(job), file = file_] {
		if (asked != plan_asked_.load()) return;
		QStringList lines;
		QString failed;
		std::error_code e;
		if (!job.tracks.empty() && !job.folder.empty() && std::filesystem::is_directory(job.folder, e)) {
			try {
				Library library(file);
				lines = plan_lines(convert_plan(library, job), job.replace);
			} catch (const std::exception& error) {
				failed = QString::fromUtf8(error.what());
			}
		}
		QMetaObject::invokeMethod(this, [this, asked, lines, failed] {
			if (asked != plan_asked_.load()) return;
			convert_planned_ = lines;
			convert_planning_ = false;
			emit convertPlannedChanged();
			if (!failed.isEmpty()) say(failed);
		}, Qt::QueuedConnection);
	});
}

QStringList LibraryStore::plan_lines(const ConvertPlan& plan, bool replace) const {
	QStringList lines;
	if (!plan.refused.empty())
		return {tr("Nothing would be made or removed: Arietta keeps a record in this folder of what it made there (%1), and what lies under that name is not one it can read.").arg(QStringLiteral(".arietta-converted"))};
	if (plan.fresh > 0) lines << tr("%n file(s) to make.", "", (int)plan.fresh);
	if (plan.outdated > 0) lines << tr("%n file(s) made here before from music, names or choices that have changed since: made again.", "", (int)plan.outdated);
	if (plan.current > 0)
		lines << (replace ? tr("%n file(s) made here before as they would be made now: made again all the same.", "", (int)plan.current)
		                  : tr("%n file(s) made here before as they would be made now: left as they are.", "", (int)plan.current));
	if (plan.foreign > 0)
		lines << (replace ? tr("%n file(s) there that Arietta did not make, or that were changed since: made again.", "", (int)plan.foreign)
		                  : tr("%n file(s) there that Arietta did not make, or that were changed since: left as they are.", "", (int)plan.foreign));
	if (plan.library > 0)
		lines << tr("%n file(s) there that are music of the library itself: never written over.", "", (int)plan.library);
	if (plan.removed > 0) lines << tr("%n file(s) made here before for this alone and no longer part of it: removed.", "", (int)plan.removed);
	return lines;
}

void LibraryStore::convert(const QVariantMap& what, const QVariantMap& o) {
	if (converting_.value(QStringLiteral("state")).toString() == QStringLiteral("working")) return;
	if (convert_thread_.joinable()) convert_thread_.join();
	ConvertJob job = convertJob(what, o);
	if (job.tracks.empty() || job.folder.empty()) return;
	stop_convert_ = false;
	converting_ = {{"state", "working"}, {"done", 0}, {"total", (int)job.tracks.size()}, {"folder", QString::fromStdString(job.folder)}, {"what", what}};
	emit convertingChanged();
	convert_thread_ = std::thread([this, what, job = std::move(job)]() mutable {
		ConvertReport report;
		QString failed;
		job.cancelled = [this] { return stop_convert_.load(); };
		try {
			Library library(file_);
			report = convert_tracks(library, job, [this](const ConvertProgress& p) {
				const QString current = QString::fromStdString(p.current);
				QMetaObject::invokeMethod(this, [this, p, current] {
					if (converting_.value(QStringLiteral("state")).toString() != QStringLiteral("working")) return;
					converting_[QStringLiteral("done")] = (int)p.done;
					converting_[QStringLiteral("total")] = (int)p.total;
					converting_[QStringLiteral("current")] = current;
					emit convertingChanged();
				}, Qt::QueuedConnection);
			});
		} catch (const std::exception& e) {
			failed = QString::fromUtf8(e.what());
		}
		QStringList problems, notes;
		for (const auto& [track, why] : report.problems) problems << QString::fromStdString(track) + QStringLiteral(": ") + QString::fromStdString(why);
		if (!failed.isEmpty()) problems << failed;
		for (const std::string& n : report.notes) notes << QString::fromStdString(n);
		const QString folder = QString::fromStdString(job.folder);
		QMetaObject::invokeMethod(this, [this, report, problems, notes, folder, what] {
			converting_ = {{"state", "done"},       {"made", (int)report.made},         {"kept", (int)report.kept}, {"removed", (int)report.removed},
			               {"problems", problems},  {"notes", notes},                   {"playlist", QString::fromStdString(report.playlist_file)},
			               {"folder", folder},      {"cancelled", report.cancelled}, {"folderUrl", QUrl::fromLocalFile(folder).toString()}, {"what", what}};
			emit convertingChanged();
		}, Qt::QueuedConnection);
	});
}

void LibraryStore::stopConvert() { stop_convert_ = true; }

bool LibraryStore::convertedFor(const QVariantMap& what) const { return converting_.value(QStringLiteral("what")).toMap() == what; }

void LibraryStore::waitForConvert() {
	if (convert_thread_.joinable()) convert_thread_.join();
	QCoreApplication::sendPostedEvents(this, QEvent::MetaCall);
}

// --- From another player ------------------------------------------------------------------------

QVariantList LibraryStore::otherPlayers() {
	QVariantList out;
	// (ARIETTA_OTHER_PLAYERS_HOME: another folder to look in, for tests and pictures.)
	const QString home = qEnvironmentVariable("ARIETTA_OTHER_PLAYERS_HOME");
	for (const PlayerSource& p : home.isEmpty() ? find_players(home_folder()) : find_players(home.toStdString(), false))
		out.push_back(QVariantMap{{"kind", QString::fromStdString(p.kind)}, {"name", QString::fromStdString(p.name)}, {"file", QString::fromStdString(p.file)}});
	return out;
}

namespace {

// What taking in a record does, or would do, in a few lines.
QStringList import_lines(const ImportReport& r) {
	QStringList lines;
	lines << LibraryStore::tr("Found in the library: %1 of the %n file(s) its record names.", "", r.tracks).arg(r.matched);
	if (r.unmatched + r.unclear > 0) {
		lines << LibraryStore::tr("Not found, or not clear which track is meant: %n file(s).", "", r.unmatched + r.unclear);
		for (const std::string& path : r.unmatched_examples) lines << QStringLiteral("    ") + QString::fromStdString(path);
	}
	if (r.ratings > 0) lines << LibraryStore::tr("Ratings for %n track(s) that have none here.", "", r.ratings);
	if (r.ratings_kept > 0) lines << LibraryStore::tr("%n track(s) rated otherwise here keep their own rating.", "", r.ratings_kept);
	if (r.plays > 0) lines << LibraryStore::tr("Plays added to the counts: %n.", "", (int)std::min<int64_t>(r.plays, INT32_MAX));
	if (r.skips > 0) lines << LibraryStore::tr("Skips added to the counts: %n.", "", (int)std::min<int64_t>(r.skips, INT32_MAX));
	if (r.last_played > 0) lines << LibraryStore::tr("Last played there, later than here: %n track(s).", "", r.last_played);
	for (const auto& [name, entries] : r.playlists) lines << LibraryStore::tr("Playlist “%1”: %n track(s).", "", entries).arg(QString::fromStdString(name));
	for (const std::string& name : r.playlists_there)
		lines << LibraryStore::tr("Playlist “%1”: there is one of that name here, which stays as it is.").arg(QString::fromStdString(name));
	if (r.entries_left_out > 0) lines << LibraryStore::tr("Playlist entries not found in the library: %n.", "", r.entries_left_out);
	return lines;
}

bool changes_anything(const ImportReport& r) { return r.ratings > 0 || r.plays > 0 || r.skips > 0 || r.last_played > 0 || !r.playlists.empty(); }

}  // namespace

void LibraryStore::lookAtPlayer(const QString& file) {
	const QString path = file.startsWith(QStringLiteral("file:")) ? QUrl(file).toLocalFile() : file;
	if (path.isEmpty() || player_import_.value(QStringLiteral("state")).toString() == QStringLiteral("taking")) return;
	runPlayerImport(path, false);
}

void LibraryStore::takeInPlayer() {
	if (player_import_.value(QStringLiteral("state")).toString() != QStringLiteral("plan") || !player_import_.value(QStringLiteral("changes")).toBool()) return;
	runPlayerImport(player_import_.value(QStringLiteral("file")).toString(), true);
}

int LibraryStore::ratingsUnread() {
	int n = 0;
	guarded([&] { n = library_.ratings_unread(); });
	return n;
}

void LibraryStore::readRatingsInFiles() {
	guarded([&] {
		if (library_.read_ratings_again() > 0) rescan();
	});
}

void LibraryStore::forgetPlayerImport() {
	const QString state = player_import_.value(QStringLiteral("state")).toString();
	if (state == QStringLiteral("reading") || state == QStringLiteral("taking")) return;
	player_import_.clear();
	emit playerImportChanged();
}

// Read in a thread of its own (a record may hold a hundred thousand songs, and is copied before
// it is read), with a connection of its own to the library; the answer comes back to this thread.
void LibraryStore::runPlayerImport(const QString& file, bool write) {
	if (import_thread_.joinable()) import_thread_.join();
	player_import_ = {{"state", write ? "taking" : "reading"}, {"file", file}, {"player", player_import_.value(QStringLiteral("player"))}};
	emit playerImportChanged();
	import_thread_ = std::thread([this, file, write] {
		QVariantMap result{{"file", file}};
		try {
			const PlayerRecord record = read_player(file.toStdString());
			Library library(file_);
			const ImportReport report = library.import_player(record, write);
			result[QStringLiteral("state")] = write ? QStringLiteral("done") : QStringLiteral("plan");
			result[QStringLiteral("player")] = QString::fromStdString(report.player);
			QStringList lines = import_lines(report);
			if (!write && !changes_anything(report)) lines << tr("There is nothing in it that the library does not have already.");
			result[QStringLiteral("lines")] = lines;
			result[QStringLiteral("changes")] = changes_anything(report);
		} catch (const std::exception& e) {
			result[QStringLiteral("state")] = QStringLiteral("failed");
			result[QStringLiteral("lines")] = QStringList{tr("Its record could not be read: %1").arg(QString::fromUtf8(e.what()))};
		}
		QMetaObject::invokeMethod(this, [this, result, write] {
			player_import_ = result;
			emit playerImportChanged();
			if (write && result.value(QStringLiteral("state")).toString() == QStringLiteral("done")) {
				reload();
				emit contentChanged();
			}
		}, Qt::QueuedConnection);
	});
}

void LibraryStore::waitForPlayerImport() {
	for (;;) {
		const QString state = player_import_.value(QStringLiteral("state")).toString();
		if (state != QStringLiteral("reading") && state != QStringLiteral("taking")) return;
		if (import_thread_.joinable()) import_thread_.join();
		QCoreApplication::sendPostedEvents(this, QEvent::MetaCall);
	}
}

bool LibraryStore::holds(qint64 track) {
	bool there = false;
	guarded([&] {
		TrackRow t;
		there = library_.track(track, t);
	});
	return there;
}

qint64 LibraryStore::trackAt(const arietta::TrackRef& ref) {
	qint64 track = 0;
	guarded([&] { track = library_.find_track(ref); });
	return track;
}

qint64 LibraryStore::albumOfTrack(qint64 track) {
	TrackRow t;
	guarded([&] { library_.track(track, t); });
	return t.album_id;
}

QVariantList LibraryStore::otherForms(const QVariantList& tracks) {
	QVariantList out = tracks;
	guarded([&] {
		std::vector<int64_t> ids;
		for (const QVariant& t : tracks) ids.push_back(t.toLongLong());
		std::map<int64_t, TrackRow> listed;
		for (TrackRow& t : library_.tracks(ids)) listed.emplace(t.id, std::move(t));
		std::map<int64_t, std::vector<TrackRow>> albums;
		for (qsizetype i = 0; i < out.size(); ++i) {
			const auto t = listed.find(ids[(size_t)i]);
			if (t == listed.end() || t->second.subtrack < 0) continue;
			const auto [album, unread] = albums.try_emplace(t->second.album_id);
			if (unread) album->second = library_.album_tracks(t->second.album_id, true);
			for (const TrackRow& other : album->second)
				if (other.alternate && other.path == t->second.path && other.subtrack == t->second.subtrack) out[i] = (qint64)other.id;
		}
	});
	return out;
}

QVariantList LibraryStore::otherFormOfAlbum(qint64 album) {
	QVariantList out;
	guarded([&] {
		for (const TrackRow& t : library_.album_tracks(album, true))
			if (t.alternate) out.push_back((qint64)t.id);
	});
	return out;
}

QString LibraryStore::coverOfTrack(qint64 track) {
	QString url;
	if (track <= 0) return url;
	guarded([&] {
		TrackRow t;
		AlbumRow a;
		if (library_.track(track, t) && t.album_id > 0 && library_.album(t.album_id, a)) url = cover_url(a);
	});
	return url;
}

QString LibraryStore::coverOfPerson(qint64 person, bool composer) {
	if (person <= 0) return {};
	const qint64 key = composer ? -person : person;
	if (const auto it = person_covers_.constFind(key); it != person_covers_.constEnd()) return *it;
	QString url;
	guarded([&] {
		AlbumQuery first;
		first.person = person;
		first.role = composer ? Role::Composer : Role::AlbumArtist;
		first.order = AlbumQuery::Order::Year;
		first.pictured = true;
		first.limit = 1;
		for (const AlbumRow& a : library_.albums(first)) url = cover_url(a);
		person_covers_.insert(key, url);
	});
	return url;
}

QString LibraryStore::coverOfAlbum(qint64 album) {
	QString url;
	guarded([&] {
		AlbumRow a;
		if (library_.album(album, a)) url = cover_url(a);
	});
	return url;
}

QString LibraryStore::coverFileOfAlbum(qint64 album) {
	QString file;
	guarded([&] {
		AlbumRow a;
		if (library_.album(album, a) && !a.cover.empty() && !a.cover_embedded) file = text(a.cover);
	});
	return file;
}

void LibraryStore::say(const QString& what) {
	if (what == notice_) return;
	notice_ = what;
	emit noticeChanged();
}

void LibraryStore::dismissNotice() { say({}); }

// A track's rating: 0 (none) to 10, in half stars. Written to the library, and shown at once
// wherever the track stands in a list.
void LibraryStore::rate(qint64 track, int rating) {
	rating = std::clamp(rating, 0, 10);
	guarded([&] {
		library_.set_rating(track, rating);
		++tracks_revision_;
		for (RowModel* list : trackLists())
			for (int row = 0; row < list->count(); ++row)
				if (list->value(row, QStringLiteral("trackId")).toLongLong() == track) list->set(row, QStringLiteral("rating"), rating);
		if (searching_) search(last_search_);
		emit ratingChanged(track);
		smartListsLater();
	});
}

int LibraryStore::rateTracks(const QVariantList& tracks, int rating) {
	rating = std::clamp(rating, 0, 10);
	QSet<qint64> ids;
	for (const QVariant& t : tracks)
		if (const qint64 id = t.toLongLong(); id > 0) ids.insert(id);
	if (ids.isEmpty()) return 0;
	guarded([&] {
		Library::Together change(library_);
		for (const qint64 id : ids) library_.set_rating(id, rating);
		change.done();
		++tracks_revision_;
		for (RowModel* list : trackLists()) {
			const QVariantList shown = list->values(QStringLiteral("trackId"));
			for (int row = 0; row < shown.size(); ++row)
				if (ids.contains(shown[row].toLongLong())) list->set(row, QStringLiteral("rating"), rating);
		}
		if (searching_) search(last_search_);
		for (const qint64 id : ids) emit ratingChanged(id);
		smartListsLater();
	});
	return (int)ids.size();
}

void LibraryStore::smartListsLater() {
	for (int row = 0; row < playlists_.count(); ++row)
		if (playlists_.value(row, QStringLiteral("smart")).toBool()) {
			smart_later_.start();
			return;
		}
}

QString LibraryStore::fileOf(qint64 track) {
	QString file;
	guarded([&] {
		TrackRow row;
		if (track > 0 && library_.track(track, row)) file = QString::fromStdString(row.path);
	});
	return file;
}

QString LibraryStore::folderOf(qint64 album) {
	// The folder its files are in; an album of several discs in folders of their own: the one
	// above them all.
	QString folder;
	guarded([&] {
		bool first = true;
		const auto within = [](const QString& here, const QString& in) {
			return here == in || here.startsWith(in.endsWith(QLatin1Char('/')) ? in : in + QLatin1Char('/'));
		};
		for (const TrackRow& t : library_.album_tracks(album)) {
			const QString here = QFileInfo(QString::fromStdString(t.path)).absolutePath();
			if (first) folder = here;
			first = false;
			while (!folder.isEmpty() && !within(here, folder)) {
				const QString up = QFileInfo(folder).absolutePath();
				folder = up == folder ? QString() : up;        // above the top: nothing in common
			}
		}
	});
	return folder;
}

namespace {

// The files of tracks, each once, in the order given; and the folder they all lie in.
QStringList files_of(Library& library, const QVariantList& tracks) {
	std::vector<int64_t> ids;
	for (const QVariant& t : tracks)
		if (const qint64 id = t.toLongLong(); id > 0) ids.push_back(id);
	QStringList files;
	QSet<QString> seen;
	std::unordered_map<int64_t, std::string> path_of;
	for (const TrackRow& row : library.tracks(ids)) path_of[row.id] = row.path;
	for (const int64_t id : ids)
		if (const auto p = path_of.find(id); p != path_of.end()) {
			const QString f = QString::fromStdString(p->second);
			if (!f.isEmpty() && !seen.contains(f)) {
				seen.insert(f);
				files << f;
			}
		}
	return files;
}

QString common_folder(const QStringList& files) {
	QStringList common;
	bool first = true;
	for (const QString& f : files) {
		const QStringList parts = QFileInfo(f).absolutePath().split(u'/');
		if (first) {
			common = parts;
			first = false;
			continue;
		}
		qsizetype same = 0;
		while (same < common.size() && same < parts.size() && common[same] == parts[same]) ++same;
		common = common.mid(0, same);
	}
	QString out = common.join(u'/');
	if (out.isEmpty() || out.endsWith(u':')) out += u'/';   // the root, or a drive of Windows
	return out;
}

}  // namespace

void LibraryStore::runTool(const QVariantMap& tool, qint64 track, qint64 album) {
	const QString name = tool.value(QStringLiteral("name")).toString();
	QStringList files;
	QString folder;
	guarded([&] {
		if (track > 0) {
			TrackRow row;
			if (library_.track(track, row)) files << QString::fromStdString(row.path);
			if (!files.isEmpty()) folder = QFileInfo(files.front()).absolutePath();
		} else {
			for (const TrackRow& t : library_.album_tracks(album))
				if (const QString f = QString::fromStdString(t.path); !files.contains(f)) files << f;
		}
	});
	if (track <= 0) folder = folderOf(album);
	files.removeIf([](const QString& f) { return f.isEmpty() || !QFileInfo::exists(f); });
	if (files.isEmpty()) {
		say(tr("The files are not there (any more), so %1 was not started.").arg(name));
		return;
	}
	QString why;
	if (!start_tool(tool_call(tool.value(QStringLiteral("command")).toString(), files, folder), folder, &why)) say(tr("%1 could not be started: %2").arg(name, why));
}

void LibraryStore::runToolOn(const QVariantMap& tool, const QVariantList& tracks) {
	const QString name = tool.value(QStringLiteral("name")).toString();
	QStringList files;
	guarded([&] { files = files_of(library_, tracks); });
	files.removeIf([](const QString& f) { return !QFileInfo::exists(f); });
	if (files.isEmpty()) {
		say(tr("The files are not there (any more), so %1 was not started.").arg(name));
		return;
	}
	const QString folder = common_folder(files);
	QString why;
	if (!start_tool(tool_call(tool.value(QStringLiteral("command")).toString(), files, folder), folder, &why)) say(tr("%1 could not be started: %2").arg(name, why));
}


void LibraryStore::showFiles(const QVariantList& tracks) {
	QStringList files;
	guarded([&] { files = files_of(library_, tracks); });
	files.removeIf([](const QString& f) { return !QFileInfo::exists(f); });
	if (files.isEmpty()) {
		say(tr("The files are not there (any more)."));
		return;
	}
	// A window of the file manager for each folder they lie in, the first file of it chosen there:
	// a few at most, which is what anybody would want opened at once.
	constexpr int kMostFolders = 5;
	QStringList shown_folders;
	int left_out = 0;
	for (const QString& f : files) {
		const QString folder = QFileInfo(f).absolutePath();
		if (shown_folders.contains(folder)) continue;
		if (shown_folders.size() == kMostFolders) {
			++left_out;
			continue;
		}
		shown_folders << folder;
		show_in_file_manager(f, false);
	}
	if (left_out > 0) say(tr("They lie in more folders: %n more not opened.", "", left_out));
}

QVariantMap LibraryStore::issues() const {
	const qint64 unreachable = unreachable_.size(), gone = counts_.missing_files, unreadable = counts_.unreadable_files + unseen_.size(), pictures = counts_.albums_without_picture;
	QStringList away;
	for (const auto& [folder, why] : unreachable_) away << folder;
	return {{"unreachable", unreachable}, {"gone", gone}, {"unreadable", unreadable}, {"noPicture", pictures}, {"any", unreachable + gone + unreadable + pictures > 0},
	        {"unreachableFolders", away}};
}

QVariantList LibraryStore::issueList(const QString& kind) {
	QVariantList out;
	constexpr size_t kMost = 500;
	guarded([&] {
		if (kind == QLatin1String("unreachable")) {
			for (const auto& [folder, why] : unreachable_) out.push_back(QVariantMap{{"place", folder}, {"why", why}});
		} else if (kind == QLatin1String("gone")) {
			for (const Library::GoneFile& g : library_.gone_files(kMost)) {
				const QString since = Languages::locale().toString(QDateTime::fromSecsSinceEpoch(g.since).date(), tr("d MMMM yyyy", "a date: 7 December 2026"));
				out.push_back(QVariantMap{{"place", text(g.path)}, {"why", tr("gone since %1", "a file not found any more").arg(since)}});
			}
			if (counts_.missing_files > (int64_t)out.size()) out.push_back(QVariantMap{{"more", (qint64)(counts_.missing_files - (int64_t)out.size())}});
		} else if (kind == QLatin1String("unreadable")) {
			for (const QString& file : unseen_.first(std::min(unseen_.size(), (qsizetype)kMost)))
				out.push_back(QVariantMap{{"place", file}, {"why", tr("this file could not be looked at, so what the library knows of it is left as it was")}, {"file", true}});
			const auto all = library_.unreadable_files();
			for (size_t i = 0; i < all.size() && i < kMost; ++i) out.push_back(QVariantMap{{"place", text(all[i].first)}, {"why", text(all[i].second)}, {"file", true}});
			if (all.size() > kMost) out.push_back(QVariantMap{{"more", (qint64)(all.size() - kMost)}});
		} else if (kind == QLatin1String("noPicture")) {
			for (const AlbumRow& a : library_.albums_without_picture(kMost))
				out.push_back(QVariantMap{{"place", a.artist.empty() ? text(a.title) : tr("%1 by %2", "an album and who it is by").arg(text(a.title), text(a.artist))}, {"why", QString()}, {"albumId", (qint64)a.id}});
			if (counts_.albums_without_picture > (int64_t)out.size()) out.push_back(QVariantMap{{"more", (qint64)(counts_.albums_without_picture - (int64_t)out.size())}});
		}
	});
	return out;
}

void LibraryStore::lookAtRelocation(const QString& folder, const QUrl& to_url) {
	const QString to = QDir(to_url.isLocalFile() ? to_url.toLocalFile() : to_url.toString()).canonicalPath();
	int64_t root = 0;
	bool taken = false;
	guarded([&] {
		for (const Library::Root& r : library_.roots()) {
			if (text(r.path) == folder) root = r.id;
			if (text(r.path) == to) taken = true;
		}
	});
	if (root == 0 || to.isEmpty()) {
		forgetRelocation();
		return;
	}
	stop_relocation_ = true;
	if (relocation_thread_.joinable()) relocation_thread_.join();
	stop_relocation_ = false;
	const int asked = ++relocation_asked_;
	preview_ = {};
	relocation_ = {{"folder", folder}, {"to", to}, {"state", taken ? QStringLiteral("taken") : QStringLiteral("looking")}};
	emit relocationChanged();
	if (taken) return;
	// In a thread with a connection of its own: the new place may be a share, and each file a
	// question over the network.
	relocation_thread_ = std::thread([this, root, to, asked] {
		QVariantMap found;
		Library::Relocation r;
		try {
			Library library(file_);
			r = library.look_at_relocation(root, to.toStdString(), [this] { return stop_relocation_.load(); });
			if (r.cancelled) return;
			QStringList first;
			for (const std::string& p : r.not_there_first) first << text(p);
			found = {{"state", QStringLiteral("ready")}, {"known", (qint64)r.known}, {"there", (qint64)r.there}, {"reread", (qint64)r.reread.size()},
			         {"notThere", (qint64)r.not_there}, {"notThereFirst", first}};
		} catch (const std::exception& e) {
			found = {{"state", QStringLiteral("failed")}, {"why", QString::fromUtf8(e.what())}};
		}
		QMetaObject::invokeMethod(this, [this, found, asked, r = std::move(r)]() mutable {
			if (asked != relocation_asked_) return;
			preview_ = std::move(r);
			for (auto it = found.begin(); it != found.end(); ++it) relocation_[it.key()] = it.value();
			emit relocationChanged();
		}, Qt::QueuedConnection);
	});
}

void LibraryStore::relocate() {
	if (scanning_ || relocation_.value("state").toString() != QLatin1String("ready")) return;
	const QString from = relocation_.value("folder").toString(), to = relocation_.value("to").toString();
	if (preview_.there == 0 && preview_.reread.empty()) return;
	// A removable drive or share can disappear while the listener reads the preview.
	if (QDir(to).canonicalPath() != to) {
		forgetRelocation();
		say(tr("The folder is no longer available at %1.").arg(QDir::toNativeSeparators(to)));
		return;
	}
	bool moved = false;
	std::vector<arietta::TrackRef> refs;
	guarded([&] {
		const auto roots = library_.roots();
		if (std::none_of(roots.begin(), roots.end(), [&](const Library::Root& r) { return r.id == preview_.root && text(r.path) == from; })) return;
		refs = library_.refs_in_root(preview_.root);
		moved = library_.relocate_root(preview_);
		if (!moved) say(tr("%1 is a library folder already.").arg(QDir::toNativeSeparators(to)));
	});
	forgetRelocation();
	if (!moved) return;
	emit relocated(from, to, refs);
	say(tr("%1 is looked for at %2 from now on.").arg(QDir::toNativeSeparators(from), QDir::toNativeSeparators(to)));
	unreachable_.removeIf([&](const QPair<QString, QString>& u) { return u.first == from; });
	emit foldersChanged();
	watchRoots();
	reload();
	rescan();
}

void LibraryStore::forgetRelocation() {
	stop_relocation_ = true;
	++relocation_asked_;
	preview_ = {};
	relocation_.clear();
	emit relocationChanged();
}

void LibraryStore::openBooklet(const QString& path) {
	if (!booklets_.contains(path)) return;
	if (!QFileInfo::exists(path)) {
		say(tr("The file is not there (any more): %1").arg(QDir::toNativeSeparators(path)));
		return;
	}
	const QUrl url = QUrl::fromLocalFile(path);
	if (!(open_url_ ? open_url_(url) : QDesktopServices::openUrl(url))) say(tr("No program here opens %1.").arg(QDir::toNativeSeparators(path)));
}

void LibraryStore::showPath(const QString& path) {
	if (!QFileInfo::exists(path)) {
		say(tr("The file is not there (any more): %1").arg(QDir::toNativeSeparators(path)));
		return;
	}
	show_in_file_manager(path, false);
}

void LibraryStore::showFile(qint64 track) {
	const QString file = fileOf(track);
	if (file.isEmpty()) return;
	if (!QFileInfo::exists(file)) {
		say(tr("The file is not there (any more): %1").arg(QDir::toNativeSeparators(file)));
		return;
	}
	show_in_file_manager(file, false);
}

void LibraryStore::showFolder(qint64 album) {
	const QString folder = folderOf(album);
	if (folder.isEmpty()) return;
	if (!QFileInfo(folder).isDir()) {
		say(tr("The folder is not there (any more): %1").arg(QDir::toNativeSeparators(folder)));
		return;
	}
	show_in_file_manager(folder, true);
}

int LibraryStore::ratingOf(qint64 track) {
	int rating = 0;
	guarded([&] {
		TrackRow row;
		if (track > 0 && library_.track(track, row)) rating = row.rating;
	});
	return rating;
}

// --- Looking an album up ------------------------------------------------------------------------------

// Include albums beyond the display limit of the issues list.
std::vector<qint64> LibraryStore::missingPictures() {
	std::vector<qint64> ids;
	guarded([&] {
		for (const auto& a : library_.albums_without_picture((size_t)counts_.albums_without_picture)) ids.push_back(a.id);
	});
	return ids;
}

LookupAlbum LibraryStore::lookupAlbum(qint64 album, std::vector<qint64>* ids, bool onlyMissing) {
	LookupAlbum out;
	guarded([&] {
		AlbumRow a;
		if (!library_.album(album, a)) return;
		if (onlyMissing && (!a.cover.empty() || !library_.album_picture(album).empty())) return;
		out.title = a.title;
		out.artist = a.artist;
		for (const TrackRow& t : library_.album_tracks(album, false)) {
			LookupTrack track;
			track.disc = std::max(1, t.disc);
			track.number = t.track;
			track.title = t.title;
			track.artist = t.artist;
			track.seconds = t.seconds;
			out.dsd = out.dsd || t.bits == 1;
			out.tracks.push_back(std::move(track));
			if (ids) ids->push_back((qint64)t.id);
		}
	});
	return out;
}

bool LibraryStore::setAlbumPicture(qint64 album, const QString& file) {
	bool ok = false;
	guarded([&] { ok = library_.set_album_picture(album, file.toStdString()); });
	return ok;
}

// --- What was listened to ---------------------------------------------------------------------------

void LibraryStore::noteListened(const arietta::Listened& what) {
	try {
		Library::Listen l;
		l.track = what.library_track;
		l.seconds = what.seconds;
		l.counted = what.counted;
		l.title = what.title;
		l.artist = what.artist;
		l.album = what.album;
		l.length = what.duration;
		l.format = what.codec;
		l.dsd = what.dsd;
		l.lossless = what.dsd || what.whole_numbers;
		if (library_.add_listen(l)) emit listeningChanged();
	} catch (const std::exception&) {
		// Like counting: not worth a word to the listener.
	}
}

void LibraryStore::noteLeft(const arietta::Listened& what) {
	if (what.library_track <= 0) return;
	try {
		library_.note_left(what.library_track, what.left_at, what.duration, what.ended);
	} catch (const std::exception&) {
		// As with the record: not worth a word. The track begins at its beginning next time.
	}
}

double LibraryStore::leftOff(qint64 track) {
	if (track <= 0) return 0;
	try {
		return library_.left_off(track);
	} catch (const std::exception&) {
		return 0;
	}
}

void LibraryStore::forgetListening() {
	guarded([&] { library_.forget_listens(); });
	emit listeningChanged();
}

QString LibraryStore::lengthText(double seconds) {
	const qint64 minutes = (qint64)(seconds / 60 + 0.5);
	if (minutes < 1) return seconds > 0 ? tr("under a minute") : tr("nothing");
	if (minutes < 60) return tr("%1 min").arg(minutes);
	return minutes % 60 == 0 ? tr("%1 h").arg(minutes / 60) : tr("%1 h %2 min").arg(minutes / 60).arg(minutes % 60);
}

QVariantMap LibraryStore::home() {
	QVariantMap out;
	guarded([&] {
		const auto album_map = [&](const AlbumRow& a) {
			return QVariantMap{{"albumId", (qint64)a.id}, {"title", text(a.title)}, {"artist", text(a.artist)}, {"year", a.year}, {"cover", cover_url(a)}};
		};
		QVariantList going;
		for (const auto& [t, at] : library_.left_off_tracks(6)) {
			AlbumRow a;
			const QString cover = t.album_id > 0 && library_.album(t.album_id, a) ? cover_url(a) : QString();
			going.append(QVariantMap{{"trackId", (qint64)t.id}, {"title", text(t.title)}, {"artist", text(t.artist)}, {"album", text(t.album)},
			                         {"albumId", (qint64)t.album_id}, {"cover", cover}, {"place", at}, {"seconds", t.seconds},
			                         {"placeText", tr("%1 of %2").arg(timeText(at), timeText(t.seconds))}});
		}
		QVariantList played, added;
		for (const AlbumRow& a : library_.albums_played_lately(12)) played.append(album_map(a));
		AlbumQuery newest;
		newest.order = AlbumQuery::Order::Added;
		newest.descending = true;
		newest.limit = 12;
		for (const AlbumRow& a : library_.albums(newest)) added.append(album_map(a));
		out["goOn"] = going;
		out["played"] = played;
		out["added"] = added;
	});
	return out;
}

QVariantMap LibraryStore::listening(int period) {
	QVariantMap out;
	guarded([&] {
		// Whole days in the listener's own time: "the last seven days" is today and the six before it.
		const QDate today = QDate::currentDate();
		const QDate begin = period == 0 ? today.addDays(-6) : period == 1 ? today.addDays(-29) : period == 2 ? QDate(today.year(), today.month(), 1).addMonths(-11) : QDate();
		const qint64 from = begin.isValid() ? begin.startOfDay().toSecsSinceEpoch() : 0;
		const Library::ListeningTotals t = library_.listening_totals(from, 0);
		const qint64 since = library_.listening_since();
		out["period"] = period;
		out["seconds"] = t.seconds;
		out["plays"] = t.plays;
		out["tracks"] = t.tracks;
		out["albums"] = t.albums;
		out["artists"] = t.artists;
		out["days"] = t.days;
		out["timeText"] = lengthText(t.seconds);
		// A day's share, over the days of the time asked about (of everything: since the first thing heard).
		const QDate first = from != 0 ? begin : t.first != 0 ? QDateTime::fromSecsSinceEpoch(t.first).date() : today;
		const qint64 span = std::max<qint64>(1, first.daysTo(today) + 1);
		out["perDayText"] = t.seconds > 0 ? lengthText(t.seconds / (double)span) : QString();
		out["sinceText"] = since != 0 ? Languages::locale().toString(QDateTime::fromSecsSinceEpoch(since).date(), tr("d MMMM yyyy", "a date: 7 December 2026")) : QString();
		const double all = std::max(1e-9, t.dsd_seconds + t.lossless_seconds + t.lossy_seconds);
		out["dsdShare"] = t.dsd_seconds / all;
		out["losslessShare"] = t.lossless_seconds / all;
		out["lossyShare"] = t.lossy_seconds / all;

		// A bar a day, or a bar a month where days would be too many to tell apart.
		const bool by_days = period <= 1 || (period == 3 && span <= 62);
		QVariantList bars;
		for (const Library::Slice& slice : library_.listening_spread(by_days ? Library::Spread::Days : Library::Spread::Months, from != 0 ? from : t.first, 0)) {
			const QString label = text(slice.label);
			const QDate day = QDate::fromString(by_days ? label : label + QStringLiteral("-01"), Qt::ISODate);
			const QLocale shown = Languages::locale();
			bars.push_back(QVariantMap{{"label", by_days ? shown.toString(day, period == 0 ? tr("ddd d", "a day under a bar: Mon 7") : QStringLiteral("d")) : shown.toString(day, QStringLiteral("MMM"))},
			                           {"long", shown.toString(day, by_days ? tr("dddd, d MMMM", "a day: Monday, 7 December") : tr("MMMM yyyy", "a month: December 2026"))},
			                           {"seconds", slice.seconds},
			                           {"text", slice.seconds > 0 ? lengthText(slice.seconds) : QString()}});
		}
		if (t.listens == 0) bars.clear();
		out["bars"] = bars;
		out["barsBy"] = by_days ? QStringLiteral("days") : QStringLiteral("months");
		QVariantList hours, weekdays;
		for (const Library::Slice& slice : library_.listening_spread(Library::Spread::Hours, from, 0)) hours.push_back(slice.seconds);
		for (const Library::Slice& slice : library_.listening_spread(Library::Spread::Weekdays, from, 0)) weekdays.push_back(slice.seconds);
		out["hours"] = hours;
		out["weekdays"] = weekdays;

		const auto list = [&](Library::Most what, int limit) {
			QVariantList rows;
			for (const Library::Listened& l : library_.most_listened(what, from, 0, limit)) {
				const QString said = what == Library::Most::Tracks ? tr("%1 × · %2").arg(l.plays).arg(lengthText(l.seconds)) : lengthText(l.seconds);
				rows.push_back(QVariantMap{{"name", text(l.name)}, {"by", text(l.by)}, {"id", (qint64)l.id}, {"plays", l.plays}, {"seconds", l.seconds}, {"text", said}});
			}
			return rows;
		};
		out["artistList"] = list(Library::Most::Artists, 10);
		out["albumList"] = list(Library::Most::Albums, 10);
		out["trackList"] = list(Library::Most::Tracks, 10);
		out["genreList"] = list(Library::Most::Genres, 8);

		QVariantList recent;
		const QDateTime now = QDateTime::currentDateTime();
		for (const Library::ListenRow& r : library_.listens(40)) {
			const QDateTime at = QDateTime::fromSecsSinceEpoch(r.at);
			const qint64 days_ago = at.date().daysTo(now.date());
			const QString when = (days_ago == 0 ? tr("today") : days_ago == 1 ? tr("yesterday") : Languages::locale().toString(at.date(), tr("d MMM", "a day: 7 Dec"))) +
			                     QStringLiteral(" ") + at.time().toString(QStringLiteral("HH:mm"));
			recent.push_back(QVariantMap{{"when", when}, {"title", text(r.title)}, {"artist", text(r.artist)}, {"album", text(r.album)}, {"albumId", (qint64)r.album_id},
			                             {"trackId", (qint64)r.track}, {"text", r.counted ? QString() : tr("%1 of it").arg(lengthText(r.seconds))}, {"counted", r.counted}, {"there", r.there}});
		}
		out["recent"] = recent;
		const std::pair<int, int> played = library_.played_of_all();
		out["played"] = played.first;
		out["all"] = played.second;
	});
	return out;
}

void LibraryStore::countHeard(qint64 track, bool heard) {
	try {
		if (heard) library_.count_play(track);
		else library_.count_skip(track);
		smartListsLater();
	} catch (const std::exception&) {
		// Counting is not worth a word to the listener.
	}
}
