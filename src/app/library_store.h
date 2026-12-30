// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The library as the window sees it: lists to show, and the scan in a thread of its own.
#include <functional>
#include <QHash>
#include <QObject>
#include <QPointer>
#include <QThreadPool>
#include <QTimer>
#include <QStringList>
#include <QUrl>
#include <QJsonObject>
#include <QVariantMap>

#include <atomic>
#include <memory>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "app/row_model.h"
#include "engine/session.h"
#include "library/convert.h"
#include "library/library.h"
#include "library/lookup.h"
#include "library/names_job.h"
#include "library/watch.h"

class LibraryStore : public QObject {
	Q_OBJECT
	Q_PROPERTY(RowModel* albums READ albums CONSTANT)
	Q_PROPERTY(RowModel* artists READ artists CONSTANT)
	Q_PROPERTY(RowModel* albumTracks READ albumTracks CONSTANT)
	Q_PROPERTY(QVariantMap album READ album NOTIFY albumChanged)
	Q_PROPERTY(RowModel* artistAlbums READ artistAlbums CONSTANT)
	Q_PROPERTY(QString artistName READ artistName NOTIFY artistChanged)
	Q_PROPERTY(int artistTracks READ artistTracks NOTIFY artistChanged)
	// Classical music: the composers, and one composer's works with their recordings (a row per
	// recording; "work" is the work's name, empty for the pieces that name none).
	Q_PROPERTY(RowModel* composers READ composers CONSTANT)
	// Which composers `composers` lists: those of classical music (Library::classical_composers),
	// or every one (most of them writers of songs).
	Q_PROPERTY(bool everyComposer READ everyComposer WRITE setEveryComposer NOTIFY everyComposerChanged)
	Q_PROPERTY(RowModel* composerWorks READ composerWorks CONSTANT)
	Q_PROPERTY(QString composerName READ composerName NOTIFY composerChanged)
	Q_PROPERTY(RowModel* foundArtists READ foundArtists CONSTANT)
	Q_PROPERTY(RowModel* foundAlbums READ foundAlbums CONSTANT)
	Q_PROPERTY(RowModel* foundTracks READ foundTracks CONSTANT)
	Q_PROPERTY(QStringList folders READ folders NOTIFY foldersChanged)
	Q_PROPERTY(bool scanning READ scanning NOTIFY scanChanged)
	Q_PROPERTY(QString scanText READ scanText NOTIFY scanChanged)
	// How far the scan has read the files it has to read, 0 to 1; -1 while that is not known yet
	// (the folders are being listed) or no longer counts (the albums are being put together).
	Q_PROPERTY(double scanProgress READ scanProgress NOTIFY scanChanged)
	Q_PROPERTY(QString watchText READ watchText NOTIFY scanChanged)
	Q_PROPERTY(QString summary READ summary NOTIFY contentChanged)
	// What needs a look (Settings, Library): "unreachable" (library folders the last scan could not
	// reach or read), "gone" (files not found any more), "unreadable", "noPicture" (albums), each a
	// count; "any" if one of them is not 0; "unreachableFolders", those folders. issueList() gives
	// what each count is made of.
	Q_PROPERTY(QVariantMap issues READ issues NOTIFY issuesChanged)
	// A library folder found again elsewhere: lookAtRelocation() reads what the library knows of it
	// and how much of that is at the new place, in a thread, and changes nothing ("folder", "to",
	// "state": "looking", "ready", "taken" (the new place is a library folder already), "failed";
	// "known", "there", "reread", "notThere", "notThereFirst"); relocate() then moves it there and
	// scans; forgetRelocation() leaves it as it was.
	Q_PROPERTY(QVariantMap relocation READ relocation NOTIFY relocationChanged)
	Q_PROPERTY(bool empty READ empty NOTIFY contentChanged)
	Q_PROPERTY(QString notice READ notice NOTIFY noticeChanged)
	Q_PROPERTY(bool measuring READ measuring NOTIFY measureChanged)
	Q_PROPERTY(bool measurementStopped READ measurementStopped NOTIFY measureChanged)
	Q_PROPERTY(QString loudnessText READ loudnessText NOTIFY measureChanged)
	// Names are being written into files (writeNames), and how far that is.
	Q_PROPERTY(bool writingNames READ writingNames NOTIFY namesWriteChanged)
	Q_PROPERTY(QString namesWriteText READ namesWriteText NOTIFY namesWriteChanged)
	Q_PROPERTY(QVariantMap playerImport READ playerImport NOTIFY playerImportChanged)
	Q_PROPERTY(RowModel* playlists READ playlists CONSTANT)
	Q_PROPERTY(RowModel* stations READ stations CONSTANT)
	Q_PROPERTY(RowModel* playlistEntries READ playlistEntries CONSTANT)
	Q_PROPERTY(QVariantMap playlist READ playlist NOTIFY playlistChanged)
	Q_PROPERTY(RowModel* ruleTracks READ ruleTracks CONSTANT)
	Q_PROPERTY(RowModel* folderFolders READ folderFolders CONSTANT)
	Q_PROPERTY(RowModel* folderTracks READ folderTracks CONSTANT)
	Q_PROPERTY(QVariantMap folder READ folder NOTIFY folderChanged)
	// How the albums page and the tracks page are narrowed and sorted (see setAlbumsView), and
	// how many albums there are without that.
	Q_PROPERTY(QVariantMap albumsView READ albumsView WRITE setAlbumsView NOTIFY albumsViewChanged)
	Q_PROPERTY(int albumsAll READ albumsAll NOTIFY contentChanged)
	Q_PROPERTY(RowModel* tracks READ tracks CONSTANT)
	Q_PROPERTY(QVariantMap tracksView READ tracksView WRITE setTracksView NOTIFY tracksViewChanged)
	Q_PROPERTY(QString tracksTime READ tracksTime NOTIFY tracksShown)

public:
	// `quick`: the window is to be there at once. The albums and the playlists are read here, what takes
	// longer in a large library (the artists, the composers, the numbers, the choices above the
	// lists) by a thread, and shown as soon as it is there; until then those are empty.
	explicit LibraryStore(const QString& file, QObject* parent = nullptr, bool quick = false);
	~LibraryStore() override;

	RowModel* albums() { return &albums_; }
	RowModel* artists() { return &artists_; }
	RowModel* albumTracks() { return &album_tracks_; }
	QVariantMap album() const { return album_; }
	RowModel* artistAlbums() { return &artist_albums_; }
	QString artistName() const { return artist_name_; }
	int artistTracks() const { return artist_tracks_; }
	RowModel* composers() { return &composers_; }
	bool everyComposer() const { return every_composer_; }
	void setEveryComposer(bool every);
	RowModel* composerWorks() { return &composer_works_; }
	QString composerName() const { return composer_name_; }
	Q_INVOKABLE void showComposer(qint64 person);
	RowModel* foundArtists() { return &found_artists_; }
	RowModel* foundAlbums() { return &found_albums_; }
	RowModel* foundTracks() { return &found_tracks_; }
	QStringList folders();
	// Also between a scan and the one that follows it at once, because something changed that the first
	// may have been past already: whoever waits for the names just kept waits for the second.
	bool scanning() const { return scanning_ || scan_again_; }
	QString scanText() const { return scan_text_; }
	double scanProgress() const { return scan_progress_; }
	QString watchText() const;
	QString summary() const { return summary_; }
	QVariantMap issues() const;
	// Of one kind of issues: rows of "place" (a path, or an album's title and artist), "why" and,
	// for an album, "albumId"; with "more", how many are not listed.
	Q_INVOKABLE QVariantList issueList(const QString& kind);
	bool empty() const { return empty_; }
	// Something the library has to say: what it could not do, in its own words (its file cannot
	// be written, another program is busy with it), or how taking a playlist in went.
	QString notice() const { return notice_; }
	bool measuring() const { return measuring_; }
	bool measurementStopped() const { return stop_measure_; }
	QString loudnessText() const { return loudness_text_; }
	RowModel* playlists() { return &playlists_; }
	RowModel* stations() { return &stations_; }
	RowModel* playlistEntries() { return &playlist_entries_; }
	QVariantMap playlist() const { return playlist_; }
	RowModel* ruleTracks() { return &rule_tracks_; }
	RowModel* folderFolders() { return &folder_folders_; }
	RowModel* folderTracks() { return &folder_tracks_; }
	QVariantMap folder() const { return folder_; }
	// The views of the albums page and the tracks page, as maps: "kind" ("", "dsd", "hires",
	// "cd", "lossless", "lossy", "format:FLAC"), "channels" ("", "stereo", "multichannel"),
	// "genre", "decade" (1970; 0 for any), "words", "sort" and "down". Albums sort by artist,
	// title, year, added, played, plays, length, rating, random; tracks by the keys of a rule's
	// order ("" for the library's order). Anything else in the map (how the page lays the albums
	// out) is kept and given back as it came.
	QVariantMap albumsView() const { return albums_view_; }
	void setAlbumsView(const QVariantMap& view);
	int albumsAll() const { return albums_all_; }
	// One of the booklets the open album's page names, in the program the system opens such files
	// with: only on asking, and only what the page names.
	Q_INVOKABLE void openBooklet(const QString& path);
	// What opens a file in the system's program for it (QDesktopServices::openUrl); the tests' own instead.
	void setUrlOpener(std::function<bool(const QUrl&)> opener) { open_url_ = std::move(opener); }
	RowModel* tracks() { return &tracks_; }
	QVariantMap tracksView() const { return tracks_view_; }
	void setTracksView(const QVariantMap& view);
	QString tracksTime() const { return tracks_time_; }
	// The tracks page is shown: its list is read, and kept up to date from now on (not before:
	// it may be a hundred thousand tracks).
	Q_INVOKABLE void lookAtTracks();
	// Another order at random for the albums.
	Q_INVOKABLE void shuffleAlbums();
	// What the choices can be: "formats" (each with "name" and "tracks"), "genres" (names),
	// "decades" (years).
	Q_INVOKABLE QVariantMap browseChoices();
	// What a page shows as a rule, to be kept as a playlist that keeps itself: "albums" (its
	// tracks, in the library's order) or "tracks" (in the page's order).
	Q_INVOKABLE QString viewRule(const QString& which);

	Q_INVOKABLE void openAlbum(qint64 id);
	// The tracks of an artist, a genre or a year ("artist", "genre", "year"): a list of the page's
	// own, which is told of ratings and notes as the store's are, and read anew by `readRelated`.
	Q_INVOKABLE RowModel* relatedTracks(const QString& kind, const QString& value);
	Q_INVOKABLE void readRelated(RowModel* list, const QString& kind, const QString& value);
	// Which page shows somebody ("page"), and their name ("name"): "albums" for an album artist, else
	// "artist" (the tracks by them, a guest's), "composer" (their works), "credited" (the tracks they
	// conducted, wrote the words of or played on). Empty for nobody the library knows.
	Q_INVOKABLE QVariantMap personPage(qint64 person);
	Q_INVOKABLE QVariantMap trackLinks(qint64 track);
	Q_INVOKABLE void showArtist(qint64 person);
	Q_INVOKABLE void cancelSearch();
	Q_INVOKABLE void search(const QString& words);
	int searches() const { return searches_; }      // how often the library was searched (for tests)
	Q_INVOKABLE void addFolder(const QUrl& folder);
	Q_INVOKABLE void removeFolder(const QString& folder);
	Q_INVOKABLE int tracksUnder(const QString& folder);   // what removeFolder would take with it
	Q_INVOKABLE void rescan();
	Q_INVOKABLE void dismissNotice();
	// Measures how loud the music is that has not been measured yet (see loudness_job.h), in a
	// thread of its own; it can be stopped, and what was done stays done.
	Q_INVOKABLE void measureLoudness();    // asked for: also what could not be measured before
	Q_INVOKABLE void stopMeasuring();
	// From now on new music is measured by itself, after each look through the folders (wanted
	// while everything is played equally loud; without it a new album would play at its own level).
	void keepMeasured(bool on);
	void waitForMeasuring();           // for tests

	// The music as it lies in its folders. A place is named by a key: "" is the top (the
	// library's folders, or what is in the only one), otherwise "<library folder>|<path inside it>".
	Q_INVOKABLE void openFolder(const QString& key);
	// Only what these words are found in, of the folder that is open: the names of the folders inside, and its tracks'
	// titles, artists, albums and files. Another folder begins without.
	Q_INVOKABLE void filterFolder(const QString& words);
	// Where a row of the open folder's tracks stands among all of them (what playing from there goes by).
	Q_INVOKABLE int folderPlace(int row) const { return row >= 0 && row < (int)folder_places_.size() ? folder_places_[(size_t)row] : row; }
	// Every track in a folder and under it, for a playlist.
	Q_INVOKABLE QVariantList folderTrackIds(const QString& key);

	// Playlists. They are the library's (see library.h); files come in and go out as M3U.
	Q_INVOKABLE void openPlaylist(qint64 id);
	Q_INVOKABLE qint64 newPlaylist(const QString& name);
	Q_INVOKABLE bool renamePlaylist(qint64 id, const QString& name);
	Q_INVOKABLE void removePlaylist(qint64 id);
	// `leaveOutThere`: what is in the playlist already is not put in again.
	Q_INVOKABLE void addTracksToPlaylist(qint64 id, const QVariantList& tracks, bool leaveOutThere = false);
	Q_INVOKABLE void addAlbumToPlaylist(qint64 id, qint64 album, bool leaveOutThere = false);
	// How many of these tracks (or of the album's) are in the playlist already: {there, of}.
	Q_INVOKABLE QVariantMap alreadyInPlaylist(qint64 id, const QVariantList& tracks, qint64 album);
	// The listener's own notes (Library::track_note and the rest). Changed, `notesChanged` says so.
	Q_INVOKABLE QString trackNote(qint64 track);
	Q_INVOKABLE void setTrackNote(qint64 track, const QString& note);
	Q_INVOKABLE QString albumNote(qint64 album);
	Q_INVOKABLE void setAlbumNote(qint64 album, const QString& note);
	Q_INVOKABLE void removeFromPlaylist(qint64 id, int row);
	Q_INVOKABLE void removeFromPlaylistAt(qint64 id, const QVariantList& rows);   // several chosen at once
	Q_INVOKABLE void moveInPlaylist(qint64 id, int from, int to);
	// Playlists that keep themselves by a rule (library/query.h). A rule tried out: "ok", how
	// many "tracks" it finds and their "duration"; or "error" and the place "at" in the text
	// where it stops being a rule. With `show`, what it finds is in `ruleTracks` (the first
	// few hundred), to look at before the rule is kept.
	Q_INVOKABLE QVariantMap tryRule(const QString& rule, bool show = false, qint64 playlist = 0);   // playlist: the one whose rule it is
	Q_INVOKABLE qint64 newSmartPlaylist(const QString& name, const QString& rule);      // 0 if the text is no rule
	Q_INVOKABLE bool setPlaylistRule(qint64 id, const QString& rule);
	Q_INVOKABLE qint64 importPlaylist(const QUrl& file);          // the new playlist, or 0; `notice` says how it went
	Q_INVOKABLE qint64 copyPlaylist(qint64 id);                    // a copy as one of the listener's own, or 0
	Q_INVOKABLE void showPlaylistFile(qint64 id);                  // the file of one found in a folder, in the file manager
	Q_INVOKABLE bool exportPlaylist(qint64 id, const QUrl& file);
	Q_INVOKABLE static QString timeText(double seconds);

	// From now on the folders are watched, and what changes in them is taken in without being
	// asked for; a first look is taken at once, for what changed while the app was not running.
	void watchFolders(arietta::FolderWatch::Options options = {});
	// For tests: the scan that runs, if one does, has finished and its outcome is in the lists.
	void waitForScan();

	// For the playback side.
	std::vector<arietta::QueueItem> albumItems(qint64 album, bool other_form);
	// Every album of a list as it is shown, one after the other: "all" (the albums page) or
	// "artist" (the albums of the artist that is open). `starts`: where each album begins.
	std::vector<arietta::QueueItem> albumsItems(const QString& which, std::vector<size_t>* starts = nullptr);
	// The tracks of the tracks page, in its order.
	std::vector<arietta::QueueItem> shownTracksItems();
	// For the remote control (remote.h): the lists as plain data, read without touching what
	// the window shows (the window's lists are one of each: opening an album for a phone must
	// not change the album on the screen).
	QJsonObject remoteAlbums(int from, int count);
	QJsonObject remoteAlbum(qint64 album);
	QJsonObject remoteArtists();
	QJsonObject remoteArtist(qint64 person);
	QJsonObject remoteSearch(const QString& words);
	// The playlists as the window lists them, and one playlist's entries (the first 500), with
	// "there" false for an entry whose file is gone.
	QJsonObject remotePlaylists();
	QJsonObject remotePlaylist(qint64 playlist);
	bool hasPlaylist(qint64 playlist) const;
	std::vector<arietta::QueueItem> trackItems(const QList<qint64>& tracks);
	bool holds(qint64 track);                              // whether it is a track of the library (still)
	qint64 trackAt(const arietta::TrackRef& ref);          // the library's track of that file and part, or 0
	// The tracks of a folder: those directly in it, or with `below` those in the folders under it too.
	std::vector<arietta::QueueItem> folderItems(const QString& key, bool below);
	// A playlist's entries as the player takes them: those whose files are not there are left out.
	std::vector<arietta::QueueItem> playlistItems(qint64 playlist, int* first_row = nullptr, qint64 entry = 0);
	// What is in a queue, as entries of a playlist.
	// Returns how many of them were in the playlist already (put in again unless `leave_out_there`).
	int addItemsToPlaylist(qint64 playlist, const std::vector<arietta::QueueItem>& items, bool leave_out_there = false);
	int itemsInPlaylist(qint64 playlist, const std::vector<arietta::QueueItem>& items);

private:
	int addToPlaylist(qint64 id, std::vector<arietta::PlaylistAddition> what, bool leave_out_there);
	int countInPlaylist(qint64 id, const std::vector<arietta::PlaylistAddition>& what);
	std::vector<arietta::PlaylistAddition> albumAdditions(qint64 album);

public:
	Q_INVOKABLE qint64 albumOfTrack(qint64 track);
	// A disc with a stereo and a multichannel form: the lists show the first. The other form of
	// tracks in them (a track of a single form is itself), and of a whole album (none: empty).
	Q_INVOKABLE QVariantList otherForms(const QVariantList& tracks);
	Q_INVOKABLE QVariantList otherFormOfAlbum(qint64 album);
	// The picture of a track's album as the views ask for it ("" where there is none): for rows
	// that know only the track (the queue's).
	Q_INVOKABLE QString coverOfTrack(qint64 track);
	// The picture that stands for an album artist, or for a composer: that of the first of their albums by year
	// that has one ("" where none has). For rows, as they come into view.
	Q_INVOKABLE QString coverOfPerson(qint64 person, bool composer = false);
	// Corrections (Library::correct): what the listener says an album and its tracks are
	// called, kept in the library and never written into a file. `albumNames`: what the album
	// and its tracks are called now, for a page to change it: "album", "albumartist", "date",
	// "genre" (several divided by "; "), "corrected" (how many of its tracks have a
	// correction) and "tracks", each with "trackId", "track" (its number), "title", "artist".
	Q_INVOKABLE QVariantMap albumNames(qint64 album);
	// Keeps what was changed and has the files read again (the lists follow when that is
	// done; `scanning` meanwhile). `album`: the fields that are to be different for the whole
	// album, by the names above; `tracks`: for each track that is to be different its
	// "trackId" and the fields "title", "artist", "track" that are.
	Q_INVOKABLE void correctAlbum(qint64 album, const QVariantMap& fields, const QVariantList& tracks);
	// Back to what the files say, for every track of the album.
	Q_INVOKABLE void uncorrectAlbum(qint64 album);
	// What was put right, written into the files' own tags (tag_writer.h, names_job.h): the
	// one thing here that changes a music file, and only ever on the listener's own word.
	// `namesPlan`: what it would do for an album, from reading only: "files" (how many would
	// be written), "already" (how many say the names as they are) and "kept", a list of
	// {"file", "why"} for those that cannot be written to and keep their names in the library.
	// `writeNames` does it in a thread of its own: `writingNames` meanwhile, then
	// `namesWritten` with how many were written and the same kind of list, then a scan.
	Q_INVOKABLE void lookAtNames(qint64 album);
	QVariantMap namesPlan(qint64 album);          // at once, for tests
	Q_INVOKABLE void writeNames(qint64 album);
	// The library's ratings written into the files, the same way: `planRatings` looks (in a
	// thread: it reads the files), `writeRatings` does it, `ratingsWrite` says how it stands:
	// "state" ("looking", "plan", "writing", "done"), "files", "already", "kept" (as above),
	// "text" while writing, "cancelled".
	Q_PROPERTY(QVariantMap ratingsWrite READ ratingsWrite NOTIFY ratingsWriteChanged)
	QVariantMap ratingsWrite() const { return ratings_write_; }
	Q_INVOKABLE void planRatings();
	Q_INVOKABLE void writeRatings();
	Q_INVOKABLE void forgetRatingsWrite();
	// The loudness Arietta measured written into the files (ReplayGain's tags), the same way.
	Q_PROPERTY(QVariantMap loudnessWrite READ loudnessWrite NOTIFY loudnessWriteChanged)
	QVariantMap loudnessWrite() const { return loudness_write_; }
	Q_INVOKABLE void planLoudness();
	Q_INVOKABLE void writeLoudness();
	Q_INVOKABLE void forgetLoudnessWrite();
	Q_INVOKABLE void stopWritingNames();
	// Music written as files of another kind (convert.h): the tracks of an album or a playlist into
	// a folder of the listener's. `what`: {"albumId", "otherForm"} or {"playlistId"}. `options`:
	// "kind" ("flac", "alac", "wav", "opus", "aac", "mp3"), "kbps" (0: the kind's usual), "rate"
	// (the highest; 0: as the music has it), "bits" (0, 16 or 24), "stereo", "folder" (a path or a
	// file:// address), "again" (files there already made anew).
	Q_INVOKABLE QVariantList convertKinds() const;           // [{"id", "name", "lossless", "can"}]
	Q_INVOKABLE QVariantMap convertWhat(const QVariantMap& what);   // {"name", "tracks", "lossy"}
	Q_INVOKABLE QStringList convertBecomes(const QVariantMap& what, const QVariantMap& options);   // "FLAC 24/96 becomes FLAC 16/48"
	// What writing would do in the folder chosen: lines to show ("3 files to make."), none for a
	// folder that is not there yet.
	Q_INVOKABLE QStringList convertPlan(const QVariantMap& what, const QVariantMap& options);
	// The same, worked out in a thread: `convertPlanned` when it is there (`convertPlanning`
	// meanwhile); an answer to a question asked again since is dropped.
	Q_INVOKABLE void lookAtConvertPlan(const QVariantMap& what, const QVariantMap& options);
	QStringList convertPlanned() const { return convert_planned_; }
	bool convertPlanning() const { return convert_planning_; }
	Q_INVOKABLE void convert(const QVariantMap& what, const QVariantMap& options);
	Q_INVOKABLE void stopConvert();
	Q_INVOKABLE bool convertedFor(const QVariantMap& what) const;   // whether `converting` is about this
	// "state" ("working", "done"), "done", "total", "current", "made", "kept", "problems" and
	// "notes" (lines), "playlist" (the M3U file), "folder" and "folderUrl", "cancelled". Empty
	// before the first.
	Q_PROPERTY(QVariantMap converting READ converting NOTIFY convertingChanged)
	Q_PROPERTY(QStringList convertPlanned READ convertPlanned NOTIFY convertPlannedChanged)
	Q_PROPERTY(bool convertPlanning READ convertPlanning NOTIFY convertPlannedChanged)
	QVariantMap converting() const { return converting_; }
	void waitForConvert();             // for tests
	bool writingNames() const { return writing_names_; }
	QString namesWriteText() const { return names_write_text_; }
	void waitForNames();               // for tests
	// Ratings, plays and playlists that another player kept (player_import.h, Library::
	// import_player). `otherPlayers`: the records found where players keep them, {"kind",
	// "name", "file"}. `lookAtPlayer` reads one (a path or a file:// address) in a thread of its
	// own and says what taking it in would do; `takeInPlayer` does that for the record looked at.
	// `playerImport` says how it stands: "state" ("reading", "plan", "taking", "done", "failed"),
	// "player", "file", "lines" (in words), "changes" (whether taking it in would change anything).
	Q_INVOKABLE QVariantList otherPlayers();
	Q_INVOKABLE void lookAtPlayer(const QString& file);
	Q_INVOKABLE void takeInPlayer();
	Q_INVOKABLE void forgetPlayerImport();
	// Ratings other programs wrote into the files are read with everything else when a file is
	// read; a library from before has them only for files read since. How many files have not
	// been, and: read those again now (a scan).
	Q_INVOKABLE int ratingsUnread();
	Q_INVOKABLE void readRatingsInFiles();
	QVariantMap playerImport() const { return player_import_; }
	void waitForPlayerImport();        // for tests
	Q_INVOKABLE QString coverOfAlbum(qint64 album);
	QString coverFileOfAlbum(qint64 album);              // the image file itself, where the picture is one
	void countHeard(qint64 track, bool heard);
	// --- Looking an album up (lookup_client.h) -------------------------------------------
	// The album as it is asked about: what it is called and its tracks with their lengths,
	// in the order the names page shows them; `ids`: the tracks' numbers in that order.
	arietta::LookupAlbum lookupAlbum(qint64 album, std::vector<qint64>* ids, bool onlyMissing = false);
	std::vector<qint64> missingPictures();
	// A picture for the album, over what its files and folders have (Library::set_album_picture).
	// Seen after the next scan; this starts none, so that it can be kept together with names.
	bool setAlbumPicture(qint64 album, const QString& file);
	// --- Stations of internet radio (radio.h) ----------------------------------------------
	// Rows: stationId, name, url, genre, plays. Kept by their address: an address kept already
	// is not kept twice (given a name, it is renamed). 0 and a word in `notice` for what is no
	// http or https address.
	Q_INVOKABLE qint64 addStation(const QString& name, const QString& url);
	// A station found in a directory, with what the directory says of it (station_finder.h).
	qint64 keepStation(const arietta::StationRow& station);
	Q_INVOKABLE void renameStation(qint64 id, const QString& name);
	Q_INVOKABLE void removeStation(qint64 id);
	Q_INVOKABLE void moveStation(qint64 id, int to);
	// Takes in the stations of a station file (.pls) or a playlist (.m3u): how many were new.
	Q_INVOKABLE int importStations(const QUrl& file);
	// A station was listened to (it goes into the station's count, not into the record of music).
	void stationHeard(const std::string& url);
	// --- What was listened to -------------------------------------------------------------
	// Something stopped being heard (the session says so): into the library's record of it.
	void noteListened(const arietta::Listened& what);
	// Where a long track was left, and where it goes on from (library.h: going_on_from).
	void noteLeft(const arietta::Listened& what);
	double leftOff(qint64 track);
	// The library itself, for what sends to a service on the network (listenbrainz.h): its outbox
	// and the catalogue's ids of a track. In the window's thread only, like everything here.
	arietta::Library& own() { return library_; }
	// Everything a page about listening shows, for a stretch of time: 0 the last seven days,
	// 1 the last thirty, 2 the last twelve months, 3 everything. Numbers ("seconds", "plays",
	// "tracks", "albums", "artists", "days"), the same as words ("timeText", "perDayText",
	// "sinceText"), what kind of music it was ("dsdShare", "losslessShare", "lossyShare", of
	// 1), "bars" (a day or a month each: "label", "seconds", "text"; "barsBy" says which),
	// "hours" (24 numbers) and "weekdays" (7, Monday first), the lists "artists", "albums",
	// "tracks", "genres" (each entry "name", "by", "id", "plays", "seconds", "text"),
	// "recent" (the latest first: "when", "title", "artist", "album", "albumId", "trackId",
	// "text", "counted", "there"), and "played" of "all" tracks of the library.
	// What the home page shows (HomePage.qml): long tracks left in the middle ("goOn": trackId,
	// title, artist, album, albumId, cover, place, seconds, placeText), and the albums played
	// lately and added lately ("played", "added": albumId, title, artist, year, cover).
	Q_INVOKABLE QVariantMap home();
	Q_INVOKABLE QVariantMap listening(int period);
	// Forgets the record (the counts of plays beside the tracks stay).
	Q_INVOKABLE void forgetListening();
	// For words: "3 h 12 min", "47 min", "under a minute".
	Q_INVOKABLE static QString lengthText(double seconds);
	// A track's rating, 0 (none) to 10 in half stars; kept in the library with the track.
	Q_INVOKABLE void rate(qint64 track, int rating);
	int rateTracks(const QVariantList& tracks, int rating);   // as one change; how many (Playback::rateTracks says it)
	Q_INVOKABLE int ratingOf(qint64 track);
	// A track's file shown in the system's file manager, and an album's folder opened there
	// (file_manager.h); a file that is not there is said, and nothing is opened. `fileOf` and
	// `folderOf` are what they show ("" if none).
	Q_INVOKABLE void showFile(qint64 track);
	Q_INVOKABLE void showPath(const QString& path);           // a file in its folder, in the file manager
	QVariantMap relocation() const { return relocation_; }
	Q_INVOKABLE void lookAtRelocation(const QString& folder, const QUrl& to);
	Q_INVOKABLE void relocate();
	Q_INVOKABLE void forgetRelocation();
	Q_INVOKABLE void showFiles(const QVariantList& tracks);   // chosen in their folders, a few folders at most
	Q_INVOKABLE void showFolder(qint64 album);
	QString fileOf(qint64 track);
	QString folderOf(qint64 album);
	// A program of the listener's own (tools.h) for a track's file (`track`) or an album's files:
	// `tool` is {"name", "command"}. What went wrong is said.
	Q_INVOKABLE void runTool(const QVariantMap& tool, qint64 track, qint64 album = 0);
	Q_INVOKABLE void runToolOn(const QVariantMap& tool, const QVariantList& tracks);   // the files of tracks chosen
	std::string file() const { return file_; }

signals:
	void everyComposerChanged();
	void ratingChanged(qint64 track);
	void notesChanged();
	void albumChanged();
	void artistChanged();
	void composerChanged();
	void foldersChanged();
	void scanChanged();
	void namesPlanned(qint64 album, const QVariantMap& plan);     // what lookAtNames found
	void contentChanged();
	void issuesChanged();
	void relocationChanged();
	// A library folder is at `to` now: what is queued from it is to follow (Playback).
	void relocated(const QString& from, const QString& to, const std::vector<arietta::TrackRef>& relative);
	void noticeChanged();
	void playlistChanged();
	void measureChanged();
	void namesWriteChanged();
	void ratingsWriteChanged();
	void loudnessWriteChanged();
	void convertingChanged();
	void convertPlannedChanged();
	void playerImportChanged();
	void listeningChanged();           // something was added to the record of what was listened to, or it was forgotten
	void namesWritten(int written, int already, const QVariantList& kept, bool stopped);
	void folderChanged();
	void albumsViewChanged();
	void tracksViewChanged();
	void tracksShown();

protected:
	bool eventFilter(QObject* watched, QEvent* event) override;

private:
	struct ScanView;
	void reload(ScanView* prepared = nullptr);
	quint64 reload_number_ = 0;
	QVariantMap browse_choices_;
	void watchRoots();
	// Runs something that asks the library. What the library cannot do is said in `problem`; it
	// must not take the app down (an error that leaves a function Qt called would).
	template <class Work>
	void guarded(Work&& work) {
		try {
			work();
		} catch (const std::exception& e) {
			fail(e.what());
		}
	}
	void fail(const char* what) { say(QString::fromUtf8(what)); }
	void say(const QString& what);
	void reloadPlaylists();
	void reloadStations();
	void reloadAlbums();
	struct TrackTable;
	void reloadTracks(TrackTable* prepared = nullptr);
	quint64 tracks_revision_ = 0;
	// The rule of a view's choices (browse_rule), and the album query of the albums page.
	static std::string choicesRule(const QVariantMap& view);
	arietta::AlbumQuery albumsQuery(arietta::TrackQuery& having) const;
	// A rating or a play may change what a playlist that keeps itself holds: they are looked
	// at again a moment later (not at once: a click on a rating must not wait for it).
	void smartListsLater();
	QTimer smart_later_;
	QTimer retranslate_;            // another language: the words made here, made again
	// The library folder and the path inside it that a key names; false if there is no such folder.
	bool placeOf(const QString& key, arietta::Library::Root& root, std::string& inside);
	static QVariantList albumRow(const arietta::AlbumRow& a);
	static QVariantList trackRow(const arietta::TrackRow& t, bool disc_header);
	static arietta::QueueItem item(const arietta::TrackRow& t);

	std::string file_;
	arietta::Library library_;
	RowModel tracks_;
	QVariantMap albums_view_, tracks_view_;
	int albums_all_ = 0;
	QStringList booklets_;             // what the open album's page names (openBooklet opens only those)
	std::function<bool(const QUrl&)> open_url_;
	uint32_t albums_seed_ = 1;
	bool tracks_wanted_ = false;
	QString tracks_time_;
	RowModel composers_, composer_works_;
	QString composer_name_;
	qint64 shown_composer_ = 0;
	bool every_composer_ = false;
	void fillComposerWorks(bool same);
	void reloadComposers();
	int searches_ = 0;
	RowModel albums_, artists_, album_tracks_, artist_albums_, found_artists_, found_albums_, found_tracks_, playlists_, playlist_entries_, rule_tracks_, folder_folders_, folder_tracks_,
	    stations_;
	QList<QPointer<RowModel>> related_;                  // those handed out by relatedTracks() whose pages are still there
	QList<RowModel*> trackLists();                       // every list of tracks a page may show
	QVariantMap album_, playlist_, folder_;
	QString open_folder_, folder_words_;
	std::vector<int> folder_places_;
	bool folder_shown_ = false;                          // the folders page has been looked at: its lists are kept up to date
	QString artist_name_;
	QHash<qint64, QString> person_covers_;      // asked for already (composers: the number below zero), until the library changes
	int artist_tracks_ = 0;
	qint64 open_album_ = 0, shown_artist_ = 0, open_playlist_ = 0;
	QString last_search_;
	std::unique_ptr<arietta::Library> search_reader_;              // the search thread's alone, once made
	QThreadPool search_pool_;
	quint64 search_request_ = 0;
	bool searching_ = false;
	void showSearch(const arietta::SearchResult& found, const QString& words);
	QString searched_;                  // the words the results shown were found for
	bool scanning_ = false, empty_ = true;
	double scan_progress_ = -1;
	QString scan_text_, summary_, notice_;
	arietta::LibrarySummary counts_;                                    // the last summary, for issues()
	QVector<QPair<QString, QString>> unreachable_;               // folders the last scan could not reach or read, and why
	QStringList unseen_;                // files the last scan could not look at
	QVariantMap relocation_;
	arietta::Library::Relocation preview_;
	std::thread relocation_thread_;
	std::atomic<bool> stop_relocation_{false};
	int relocation_asked_ = 0;                                   // a look asked for later makes an earlier one's answer stale
	void giveMemoryBackSoon();
	std::thread scan_thread_, start_thread_;
	bool starting_ = false;            // start_thread_ has not brought its lists yet
	void readTheRest();
	std::atomic<bool> stop_scan_{false};
	QTimer share_look_;                                  // folders on a network share, looked through again now and then
	bool look_at_shares_ = false;                        // watchFolders was called
	int shares_ = 0;                                     // library folders on a network share, as the last scan found
	bool scan_again_ = false;                            // something changed while a scan was under way
	std::thread measure_thread_;
	std::atomic<bool> stop_measure_{false};              // by the listener, or as this goes
	std::atomic<bool> measure_anew_{false};              // what is being measured is no longer the library's: ended and begun again
	bool measure_after_ = false;                         // asked for while measuring: looked again when that is done
	bool measuring_ = false, keep_measured_ = false;
	// Tracks that could not be measured since the start: their albums are left when the app
	// measures by itself (after every scan), until the listener asks or Arietta starts again.
	std::set<int64_t> not_measured_;
	void measure(bool asked);
	QString loudness_text_;
	void sayLoudness();                                  // what is measured, in a line
	std::thread names_thread_;
	std::atomic<bool> stop_names_{false};
	bool writing_names_ = false;          // names, ratings or loudness: one at a time, on names_thread_
	QVariantMap ratings_write_, loudness_write_;
	QVariantMap& write_state(arietta::Written what);
	void write_state_changed(arietta::Written what);
	void planWriting(arietta::Written what);
	void startWriting(arietta::Written what);
	QString names_write_text_;
	std::thread convert_thread_;
	QStringList convert_planned_;
	bool convert_planning_ = false;
	std::atomic<int> plan_asked_{0};
	QThreadPool plan_pool_;            // one thread: the plans, one after the other
	// How much is in the playlists that keep themselves: each asks its rule of the whole library.
	// Where that takes long (counted_ms_: how long it took last; 0.4 s for five of them and a
	// million tracks) a thread counts, and until it has the numbers of before are shown.
	QThreadPool count_pool_;
	QHash<qint64, QPair<int, double>> smart_counts_;
	double counted_ms_ = 0;
	quint64 count_asked_ = 0;
	void countSmartLists();
	void showPlaylists(const std::vector<arietta::PlaylistRow>& all);
	QStringList plan_lines(const arietta::ConvertPlan& plan, bool replace) const;
	std::atomic<bool> stop_convert_{false};
	QVariantMap converting_;
	std::vector<int64_t> convertTracks(const QVariantMap& what, QString* name = nullptr);
	arietta::ConvertJob convertJob(const QVariantMap& what, const QVariantMap& options);
	std::thread import_thread_;
	QVariantMap player_import_;
	void runPlayerImport(const QString& file, bool write);
	std::unique_ptr<arietta::FolderWatch> watch_;
};
