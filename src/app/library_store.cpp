// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/library_store.h"

#include <filesystem>
#include <unordered_map>
#include <QJsonArray>
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QLocale>

#include "app/languages.h"
#include <QMetaObject>
#include <QRandomGenerator>

#include <cctype>
#include <cstdlib>

#include "engine/m3u.h"
#include "engine/radio.h"
#include "library/loudness_job.h"
#include "library/names_job.h"
#include "library/player_import.h"
#include "library/playlist_file.h"
#include "library/open_paths.h"
#include "library/scanner.h"

using namespace arietta;

namespace {

const QStringList kAlbumRoles = {"albumId", "title", "artist", "year", "format", "channels", "tracks", "cover", "seconds"};
const QStringList kTrackRoles = {"trackId", "albumId", "disc", "number", "title", "artist", "album", "seconds", "format", "discHeader", "alternate", "guessed", "rating", "year", "plays", "played", "added"};
const QStringList kPersonRoles = {"personId", "name", "albums", "tracks"};
const QStringList kFolderRoles = {"key", "name"};
const QStringList kPlaylistRoles = {"playlistId", "name", "entries", "seconds", "smart"};
const QStringList kStationRoles = {"stationId", "name", "url", "genre", "plays"};
const QStringList kEntryRoles = {"entryId", "trackId", "albumId", "title", "artist", "album", "seconds", "format", "missing", "outside"};

QString text(const std::string& s) { return QString::fromUtf8(s.data(), (qsizetype)s.size()); }

// The picture of an album as the views ask for it; the part behind "?" makes a changed picture a new one.
QString cover_url(const AlbumRow& a) {
	if (a.cover.empty()) return {};
	return QStringLiteral("image://cover/%1?%2").arg(a.id).arg(qHash(text(a.cover)));
}

}  // namespace

LibraryStore::LibraryStore(const QString& file, QObject* parent)
	: QObject(parent), file_(file.toStdString()), library_(file_), tracks_(kTrackRoles), albums_(kAlbumRoles), artists_(kPersonRoles), album_tracks_(kTrackRoles), artist_albums_(kAlbumRoles),
	  found_artists_(kPersonRoles), found_albums_(kAlbumRoles), found_tracks_(kTrackRoles), playlists_(kPlaylistRoles), playlist_entries_(kEntryRoles),
	  rule_tracks_(kTrackRoles),
	  folder_folders_(kFolderRoles), folder_tracks_(kTrackRoles), stations_(kStationRoles) {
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
	reload();
	sayLoudness();
}

LibraryStore::~LibraryStore() {
	stop_scan_ = true;
	stop_measure_ = true;
	if (scan_thread_.joinable()) scan_thread_.join();
	if (measure_thread_.joinable()) measure_thread_.join();
	stop_names_ = true;
	if (names_thread_.joinable()) names_thread_.join();
	if (import_thread_.joinable()) import_thread_.join();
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
	if (on && !scanning_) measureLoudness();
}

void LibraryStore::stopMeasuring() { stop_measure_ = true; }

void LibraryStore::waitForMeasuring() {
	while (measuring_) {
		if (measure_thread_.joinable()) measure_thread_.join();
		QCoreApplication::sendPostedEvents(this, QEvent::MetaCall);
	}
}

void LibraryStore::measureLoudness() {
	if (measuring_) return;
	if (measure_thread_.joinable()) measure_thread_.join();
	measuring_ = true;
	stop_measure_ = false;
	loudness_text_ = tr("Looking for music that has not been measured");
	emit measureChanged();
	// Like the scan: a connection of its own, and helper processes that do the decoding.
	measure_thread_ = std::thread([this] {
		QString outcome;
		try {
			Library library(file_);
			MeasureOptions options;
			options.cancelled = [this] { return stop_measure_.load(); };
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
			if (!r.problems.empty()) outcome = r.problems.size() == 1 ? tr("One track could not be measured: %1").arg(text(r.problems[0].first)) : tr("%n track(s) could not be measured.", "", (int)r.problems.size());
		} catch (const std::exception& e) {
			outcome = QString::fromUtf8(e.what());
		}
		QMetaObject::invokeMethod(this, [this, outcome] {
			measuring_ = false;
			sayLoudness();
			if (!outcome.isEmpty()) say(outcome);
		}, Qt::QueuedConnection);
	});
}

void LibraryStore::watchFolders(FolderWatch::Options options) {
	guarded([&] {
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
	QString said = s.folders == 0 ? QString() : tr("New music in these folders is taken in by itself.");
	if (s.unreachable > 0) said += QLatin1Char(' ') + tr("%n folder(s) cannot be reached now and will be looked for again.", "", s.unreachable);
	if (s.refused > 0)
		said += QLatin1Char(' ') + tr("%1 of %n folder(s) are not watched, because the system allows no more (fs.inotify.max_user_watches): what changes there is found by \"Scan again\".", "", s.refused + s.folders).arg(s.refused);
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
	        year, t.play_count, (qint64)t.last_played, (qint64)t.added};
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
	                                                        {"random", Order::Random}};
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
	tracks_view_ = view;
	emit tracksViewChanged();
	reloadTracks();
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

void LibraryStore::reloadTracks() {
	if (!tracks_wanted_) return;
	guarded([&] {
		TrackQuery query;
		QVector<QVariantList> rows;
		double seconds = 0;
		if (parse_query(viewRule(QStringLiteral("tracks")).toStdString(), (int64_t)QDateTime::currentSecsSinceEpoch(), query)) {
			const std::vector<TrackRow> found = library_.tracks_where(query);
			rows.reserve((qsizetype)found.size());
			for (const TrackRow& t : found) {
				rows.push_back(trackRow(t, false));
				seconds += t.seconds;
			}
		}
		tracks_time_ = timeText(seconds);
		tracks_.update(std::move(rows));
		emit tracksShown();
	});
}

QVariantMap LibraryStore::browseChoices() {
	QVariantMap out;
	guarded([&] {
		QVariantList formats, genres, decades;
		for (const auto& [name, count] : library_.formats()) formats.push_back(QVariantMap{{"name", text(name)}, {"tracks", count}});
		for (const GenreRow& g : library_.genres()) genres.push_back(text(g.name));
		for (const int d : library_.decades()) decades.push_back(d);
		out = {{"formats", formats}, {"genres", genres}, {"decades", decades}};
	});
	return out;
}

std::vector<QueueItem> LibraryStore::shownTracksItems() {
	QList<qint64> ids;
	ids.reserve(tracks_.count());
	for (int i = 0; i < tracks_.count(); ++i) ids.push_back(tracks_.value(i, "trackId").toLongLong());
	return trackItems(ids);
}

void LibraryStore::reload() {
	guarded([&] {
		reloadAlbums();
		reloadTracks();
		QVector<QVariantList> rows;
		for (const PersonRow& p : library_.people(Role::AlbumArtist)) rows.push_back({(qint64)p.id, text(p.name), p.albums, p.tracks});
		artists_.update(std::move(rows));
		const LibrarySummary s = library_.summary();
		empty_ = s.tracks == 0;
		albums_all_ = s.albums;
		summary_ = empty_ ? QString()
		                  : tr("%n track(s)", "", (int)s.tracks) + QStringLiteral(" · ") + tr("%n album(s)", "", (int)s.albums) + QStringLiteral(" · ") +
		                        tr("%n artist(s)", "", (int)s.artists) + QStringLiteral(" · ") + timeText(s.seconds);
		emit contentChanged();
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
		QVector<QVariantList> folders, tracks;
		QVariantList crumbs;                             // the way down to this folder: a name and a key each
		folder_.clear();
		if (found) {
			const QString prefix = QString::number(root.id) + QLatin1Char('|');
			const bool only_root = library_.roots().size() == 1;
			const FolderListing listing = library_.folder(root.id, inside);
			for (const std::string& name : listing.folders) folders.push_back({prefix + text(inside.empty() ? name : inside + "/" + name), text(name)});
			for (const TrackRow& t : listing.tracks) tracks.push_back(trackRow(t, false));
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
			for (const Library::Root& r : library_.roots()) folders.push_back({QString::number(r.id) + QLatin1Char('|'), text(r.path)});
			crumbs.push_back(QVariantMap{{"name", tr("Folders")}, {"key", QString()}});
			folder_ = {{"key", QString()}, {"path", QString()}, {"top", true}};
		}
		folder_.insert("crumbs", crumbs);
		folder_.insert("tracks", (int)tracks.size());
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
		QVector<QVariantList> rows;
		for (const PlaylistRow& p : library_.playlists()) rows.push_back({(qint64)p.id, text(p.name), p.entries, p.seconds, p.smart});
		playlists_.update(std::move(rows));
		if (open_playlist_) openPlaylist(open_playlist_);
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
	if (is_pls_file(path)) {
		read_pls(path, found, &error);
	} else {
		PlaylistFile list;
		if (read_m3u(path, list, &error))
			for (const PlaylistFileEntry& e : list.entries)
				if (is_stream_url(e.ref.path)) found.push_back({e.ref.path, e.title});
	}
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
			             {"smart", p.smart},           {"rule", text(p.rule)},  {"problem", text(p.rule_problem)}};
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

QVariantMap LibraryStore::tryRule(const QString& rule, bool show) {
	QVariantMap said;
	guarded([&] {
		const std::string typed = rule.toStdString();
		TrackQuery query;
		QueryError error;
		QVector<QVariantList> rows;
		if (!parse_query(typed, (int64_t)QDateTime::currentSecsSinceEpoch(), query, &error)) {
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

void LibraryStore::renamePlaylist(qint64 id, const QString& name) {
	guarded([&] {
		library_.rename_playlist(id, name.toStdString());
		reloadPlaylists();
	});
}

void LibraryStore::removePlaylist(qint64 id) {
	guarded([&] {
		library_.remove_playlist(id);
		if (open_playlist_ == id) openPlaylist(0);       // nothing is open any more
		reloadPlaylists();
	});
}

void LibraryStore::addTracksToPlaylist(qint64 id, const QVariantList& tracks) {
	guarded([&] {
		std::vector<PlaylistAddition> what;
		for (const QVariant& t : tracks) {
			PlaylistAddition a;
			a.track = t.toLongLong();
			if (a.track != 0) what.push_back(a);
		}
		library_.add_to_playlist(id, what);
		reloadPlaylists();
	});
}

void LibraryStore::addAlbumToPlaylist(qint64 id, qint64 album) {
	guarded([&] {
		std::vector<PlaylistAddition> what;
		for (const TrackRow& t : library_.album_tracks(album)) {
			PlaylistAddition a;
			a.track = t.id;
			what.push_back(a);
		}
		library_.add_to_playlist(id, what);
		reloadPlaylists();
	});
}

void LibraryStore::addItemsToPlaylist(qint64 id, const std::vector<QueueItem>& items) {
	guarded([&] {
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
		library_.add_to_playlist(id, what);
		reloadPlaylists();
	});
}

void LibraryStore::removeFromPlaylist(qint64 id, int row) {
	guarded([&] {
		library_.remove_from_playlist(id, row);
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

bool LibraryStore::exportPlaylist(qint64 id, const QUrl& file) {
	bool done = false;
	guarded([&] {
		std::string error;
		done = export_playlist(library_, id, (file.isLocalFile() ? file.toLocalFile() : file.toString()).toStdString(), &error);
		if (!done) say(text(error));
	});
	return done;
}

std::vector<QueueItem> LibraryStore::playlistItems(qint64 playlist, int* first_row) {
	std::vector<QueueItem> items;
	guarded([&] {
		// `first_row` comes in as a row of the playlist and goes out as the place of that entry
		// among those that can be played (or of the next one that can).
		const int wanted = first_row ? *first_row : 0;
		int row = 0;
		for (const PlaylistEntry& e : library_.playlist_entries(playlist)) {
			if (first_row && row == wanted) *first_row = (int)items.size();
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
			bool other_forms = false;
			for (const TrackRow& t : tracks) {
				if (t.alternate) {
					other_forms = true;
					continue;
				}
				rows.push_back(trackRow(t, a.discs > 1 && t.disc != disc && t.disc > 0));
				disc = t.disc;
			}
			album_ = {{"albumId", (qint64)a.id},     {"title", text(a.title)},       {"artist", text(a.artist)},   {"year", a.year},
			          {"format", text(a.format)},    {"tracks", a.tracks},           {"discs", a.discs},           {"duration", timeText(a.seconds)},
			          {"cover", cover_url(a)},       {"otherForm", other_forms},     {"channels", a.channels},     {"label", text(a.label)}};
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
			if (p.id == person) artist_name_ = text(p.name);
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

void LibraryStore::search(const QString& words) {
	guarded([&] {
		last_search_ = words;
		const SearchResult found = library_.search(words.toStdString(), 60);
		QVector<QVariantList> rows;
		for (const PersonRow& p : found.people) rows.push_back({(qint64)p.id, text(p.name), p.albums, p.tracks});
		found_artists_.reset(std::move(rows));
		rows.clear();
		for (const AlbumRow& a : found.albums) rows.push_back(albumRow(a));
		found_albums_.reset(std::move(rows));
		rows.clear();
		for (const TrackRow& t : found.tracks) rows.push_back(trackRow(t, false));
		found_tracks_.reset(std::move(rows));
	});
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
		watchRoots();
		reload();
	});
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
	emit scanChanged();
	stop_scan_ = false;
	// The scan has its own connection to the library file; this one goes on answering the window.
	scan_thread_ = std::thread([this] {
		QString outcome;
		try {
			// First the watch, then the look: nothing can change unseen between the two.
			if (watch_) watch_->wait_until_watching();
			Library library(file_);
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
				if (p.stage == ScanProgress::Stage::Listing) said = tr("Looking through the folders: %n file(s)", "", (int)p.found);
				else if (p.stage == ScanProgress::Stage::Reading) said = tr("Reading %1 of %n new or changed file(s)", "", (int)p.to_read).arg(p.read);
				else said = tr("Putting the albums together");
				QMetaObject::invokeMethod(this, [this, said] {
					scan_text_ = said;
					emit scanChanged();
				}, Qt::QueuedConnection);
			};
			const ScanResult r = scan(library, options);
			library.tidy();
			outcome = tr("%n file(s): %1 new, %2 changed, %3 moved, %4 gone", "", (int)r.found).arg(r.added).arg(r.changed).arg(r.moved).arg(r.missing);
			for (const auto& [folder, why] : r.skipped_roots) outcome += QStringLiteral("\n%1: %2").arg(text(folder), text(why));
			if (!r.unreadable.empty()) outcome += QLatin1Char('\n') + tr("%n file(s) could not be read", "", (int)r.unreadable.size());
		} catch (const std::exception& e) {
			outcome = QString::fromUtf8(e.what());
		}
		QMetaObject::invokeMethod(this, [this, outcome] {
			scanning_ = false;
			scan_text_ = outcome;
			emit scanChanged();
			reload();
			if (scan_again_ && !stop_scan_) rescan();
			else if (keep_measured_ && !stop_scan_) measureLoudness();        // what the scan found new is measured
			else sayLoudness();
		}, Qt::QueuedConnection);
	});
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

QJsonObject LibraryStore::remoteArtists() {
	QJsonArray list;
	for (int i = 0; i < artists_.count(); ++i)
		list.push_back(QJsonObject{{"id", artists_.value(i, "personId").toLongLong()}, {"name", artists_.value(i, "name").toString()}, {"albums", artists_.value(i, "albums").toInt()}});
	return {{"artists", list}};
}

QJsonObject LibraryStore::remoteArtist(qint64 person) {
	QJsonObject out;
	guarded([&] {
		for (const PersonRow& p : library_.people(Role::AlbumArtist))
			if (p.id == person) out["name"] = text(p.name);
		AlbumQuery by;
		by.person = person;
		by.order = AlbumQuery::Order::Year;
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

// The library's ratings into the files: looked at, then written, each in names_thread_ (the
// plan reads the files' tags, which for a library of many rated tracks takes a while).
void LibraryStore::planRatings() {
	if (writing_names_) return;
	if (names_thread_.joinable()) names_thread_.join();
	writing_names_ = true;
	ratings_write_ = {{"state", "looking"}};
	emit ratingsWriteChanged();
	emit namesWriteChanged();
	names_thread_ = std::thread([this] {
		NamesResult plan;
		QString failed;
		try {
			Library library(file_);
			plan = names_plan(library, 0, 0, true);
		} catch (const std::exception& e) {
			failed = QString::fromUtf8(e.what());
		}
		QMetaObject::invokeMethod(this, [this, plan, failed] {
			writing_names_ = false;
			emit namesWriteChanged();
			if (!failed.isEmpty()) {
				ratings_write_.clear();
				say(failed);
			} else {
				ratings_write_ = {{"state", "plan"}, {"files", (int)plan.written}, {"already", (int)plan.already}, {"kept", kept_list(plan)}};
			}
			emit ratingsWriteChanged();
		}, Qt::QueuedConnection);
	});
}

void LibraryStore::writeRatings() {
	if (writing_names_ || ratings_write_.value(QStringLiteral("state")).toString() != QStringLiteral("plan")) return;
	if (names_thread_.joinable()) names_thread_.join();
	writing_names_ = true;
	stop_names_ = false;
	ratings_write_ = {{"state", "writing"}, {"text", tr("Looking at the files")}};
	emit ratingsWriteChanged();
	emit namesWriteChanged();
	names_thread_ = std::thread([this] {
		NamesResult result;
		QString failed;
		try {
			Library library(file_);
			NamesOptions options;
			options.ratings = true;
			options.cancelled = [this] { return stop_names_.load(); };
			options.progress = [this](const NamesProgress& p) {
				if (p.files == 0) return;
				const QString said = p.done < p.files ? tr("Writing and checking file %1 of %2").arg(p.done + 1).arg(p.files) : tr("Written: %n file(s)", "", (int)p.files);
				QMetaObject::invokeMethod(this, [this, said] {
					if (ratings_write_.value(QStringLiteral("state")).toString() != QStringLiteral("writing")) return;
					ratings_write_[QStringLiteral("text")] = said;
					emit ratingsWriteChanged();
				}, Qt::QueuedConnection);
			};
			result = write_library_names(library, 0, 0, options);
		} catch (const std::exception& e) {
			failed = QString::fromUtf8(e.what());
		}
		QMetaObject::invokeMethod(this, [this, result, failed] {
			writing_names_ = false;
			emit namesWriteChanged();
			if (!failed.isEmpty()) say(failed);
			ratings_write_ = {{"state", "done"}, {"files", (int)result.written}, {"already", (int)result.already}, {"kept", kept_list(result)}, {"cancelled", result.cancelled}};
			emit ratingsWriteChanged();
			// The files are read again: what they say now is what the library shows.
			rescan();
		}, Qt::QueuedConnection);
	});
}

void LibraryStore::forgetRatingsWrite() {
	if (writing_names_) return;
	ratings_write_.clear();
	emit ratingsWriteChanged();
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

qint64 LibraryStore::albumOfTrack(qint64 track) {
	TrackRow t;
	guarded([&] { library_.track(track, t); });
	return t.album_id;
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
		for (RowModel* list : {&album_tracks_, &found_tracks_, &folder_tracks_, &rule_tracks_})
			for (int row = 0; row < list->count(); ++row)
				if (list->value(row, QStringLiteral("trackId")).toLongLong() == track) list->set(row, QStringLiteral("rating"), rating);
		emit ratingChanged(track);
		smartListsLater();
	});
}

void LibraryStore::smartListsLater() {
	for (int row = 0; row < playlists_.count(); ++row)
		if (playlists_.value(row, QStringLiteral("smart")).toBool()) {
			smart_later_.start();
			return;
		}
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

LookupAlbum LibraryStore::lookupAlbum(qint64 album, std::vector<qint64>* ids) {
	LookupAlbum out;
	guarded([&] {
		AlbumRow a;
		if (!library_.album(album, a)) return;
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
