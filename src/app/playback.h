// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// What plays, for the window: the session's state as properties, and what the listener can do.
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonObject>
#include <QHash>
#include <QMap>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QThreadPool>
#include <QTimer>
#include <QUrl>
#include <QVariant>
#include <QVariantList>

#include <atomic>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

#include "app/library_store.h"
#include "app/row_model.h"
#include "engine/default_device.h"
#include "engine/session.h"
#include "engine/tap.h"
#include "sound_pictures.h"
#include "library/lyrics.h"
#include "library/open_paths.h"

namespace arietta {
class PlayerMemory;
}

// Where the sound goes: the sound system's default output, one of its outputs by name, a device
// directly and exclusively, or nowhere.
struct OutputChoice {
	QString kind = QStringLiteral("default");      // "default", "pipewire", "alsa", "network", "cast", "airplay", "none"
	QString id;                                    // the PipeWire node's name, the ALSA device, or the address of a network player's description
	QString name;                                  // a network player's name, for words before it has been asked
	bool dop = false;                              // the DAC understands DSD over PCM
	QString dop_for, dop_name;                     // said of the default output: the one device meant (its id, and its name for words); empty: the first the music goes to
	bool card_volume = false;                      // the volume of DSD by the DAC's own control (direct outputs)
	double delay = 0.5;                            // an AirPlay receiver: seconds between sending and hearing
	std::shared_ptr<arietta::PlayerMemory> memory;          // a network player or Cast device: what it has shown of itself (upnp_output.h), kept with the output
	QString tracks = QStringLiteral("each");       // a network player or Cast device is given each track by itself ("each"), those that run on into each other as one ("joined"), or all in one stream ("one")
	int at_most = 0;                               // a network player or Cast device is sent nothing above 96 (kHz, with 24 bits) or 48 (with 16); 0: as the music has it
	bool given = false;                            // said on the command line: not to be replaced by what was kept
};

class Playback : public QObject {
	Q_OBJECT
	Q_PROPERTY(RowModel* outputs READ outputs CONSTANT)
	// Pictures of what is heard, for the visuals page (sound_pictures.h).
	Q_PROPERTY(SoundPictures* sound READ sound CONSTANT)
	Q_PROPERTY(QString outputKind READ outputKind NOTIFY outputChanged)
	Q_PROPERTY(QString outputId READ outputId NOTIFY outputChanged)
	Q_PROPERTY(bool dop READ dop NOTIFY outputChanged)
	// For the system's default output: the name of the one device DSD over PCM is allowed for.
	Q_PROPERTY(QString dopFor READ dopFor NOTIFY outputChanged)
	Q_PROPERTY(bool cardVolume READ cardVolume NOTIFY outputChanged)
	Q_PROPERTY(double airplayDelay READ airplayDelay NOTIFY outputChanged)
	Q_PROPERTY(int sentAtMost READ sentAtMost NOTIFY outputChanged)
	// "auto", "each" or "one": how a player on the network is given the tracks.
	Q_PROPERTY(QString tracksSent READ tracksSent NOTIFY outputChanged)
	// In a sentence: what it is sent less because it did not play more at an earlier try; "" where it is not.
	Q_PROPERTY(QString sentLess READ sentLess NOTIFY sentLessChanged)
	Q_PROPERTY(bool pairing READ pairing NOTIFY pairingChanged)
	// An endpoint of Arietta's own that is not paired with this Arietta yet ("id", "name"): the one
	// just added by its address, or chosen; empty where none is waiting for its figures.
	Q_PROPERTY(QVariantMap toPair READ toPair NOTIFY pairingChanged)
	Q_PROPERTY(bool listingOutputs READ listingOutputs NOTIFY outputsListed)
	Q_PROPERTY(QString eventFilter MEMBER event_filter_ NOTIFY eventsChanged)
	Q_PROPERTY(QString eventsText READ eventsText NOTIFY eventsChanged)
	Q_PROPERTY(QString report READ report NOTIFY reportChanged)
	Q_PROPERTY(bool reporting READ reporting NOTIFY reportChanged)
	Q_PROPERTY(QString check READ check NOTIFY checkChanged)
	Q_PROPERTY(bool checking READ checking NOTIFY checkChanged)
	Q_PROPERTY(bool checkable READ checkable NOTIFY outputChanged)
	Q_PROPERTY(bool selfTesting READ selfTesting NOTIFY checkChanged)
	Q_PROPERTY(QVariantList captures READ captures NOTIFY capturesChanged)
	Q_PROPERTY(bool capturesKnown READ capturesKnown NOTIFY capturesChanged)
	Q_PROPERTY(bool playing READ playing NOTIFY trackChanged)
	Q_PROPERTY(bool waiting READ waiting NOTIFY trackChanged)
	Q_PROPERTY(bool paused READ paused NOTIFY progressChanged)
	Q_PROPERTY(double position READ position NOTIFY progressChanged)
	Q_PROPERTY(double duration READ duration NOTIFY progressChanged)
	Q_PROPERTY(bool live READ live NOTIFY trackChanged)               // what is shown is a station: no length, no jumps
	Q_PROPERTY(QString title READ title NOTIFY trackChanged)
	Q_PROPERTY(QString artist READ artist NOTIFY trackChanged)
	Q_PROPERTY(QString albumTitle READ albumTitle NOTIFY trackChanged)
	Q_PROPERTY(qint64 albumId READ albumId NOTIFY trackChanged)
	Q_PROPERTY(qint64 trackId READ trackId NOTIFY trackChanged)
	// A track of an audio CD: which disc (its own id, as Discs::discId; "": what is shown is of none), and
	// which of its tracks, counted from 0 (-1: none). The disc need not be in a drive any more.
	Q_PROPERTY(QString discId READ discId NOTIFY trackChanged)
	Q_PROPERTY(int discTrack READ discTrack NOTIFY trackChanged)
	Q_PROPERTY(QString cover READ cover NOTIFY trackChanged)
	Q_PROPERTY(QString coverFile READ coverFile NOTIFY coverFileChanged)
	// While nothing plays: what "play" goes on with and where (the song Arietta was left on),
	// for Home's "Go on": title, artist, album, cover, trackId, place, seconds, placeText. Empty
	// while something plays or the queue is empty.
	Q_PROPERTY(QVariantMap waitingSong READ waitingSong NOTIFY progressChanged)
	// What the file holds, in the engine's words (the phone's page, the command line), and in the window's language.
	Q_PROPERTY(QString sourceText READ sourceText NOTIFY trackChanged)
	Q_PROPERTY(QString sourceWords READ sourceWords NOTIFY progressChanged)
	Q_PROPERTY(QString pathText READ pathText NOTIFY progressChanged)
	// The same for the window, in its language (path_words.h).
	Q_PROPERTY(QString pathWords READ pathWords NOTIFY progressChanged)
	Q_PROPERTY(bool bitPerfect READ bitPerfect NOTIFY progressChanged)
	// The same in short, for the bar, which has no room for the line: what becomes of the samples in a
	// word or two ("bit-perfect", "2 changes"), and the device's name, which is as long as it likes.
	Q_PROPERTY(QString pathShort READ pathShort NOTIFY progressChanged)
	Q_PROPERTY(QString pathDevice READ pathDevice NOTIFY progressChanged)
	// Why the mark's bars are lit, or why not, in a sentence or two for whoever points at them.
	Q_PROPERTY(QString exactWhy READ exactWhy NOTIFY progressChanged)
	// The device in use, where taking it directly would give it what is in the file ("name"; "louder": the system had
	// turned it down, which it does not on that way); empty where there is no such way (straight_way.cpp).
	Q_PROPERTY(QVariantMap straight READ straight NOTIFY straightChanged)
	// "Everything equally loud" is on and leaves this track at its own level: why (or empty).
	Q_PROPERTY(QString notLevelled READ notLevelled NOTIFY progressChanged)
	// The way to the device in its parts: what Arietta does to the samples, one entry per stage
	// (none: nothing), and what becomes of them from there.
	Q_PROPERTY(QStringList pathStages READ pathStages NOTIFY progressChanged)
	// Arietta's own volume where it changes the samples ("volume -12.0 dB"), else "".
	Q_PROPERTY(QString ownVolume READ ownVolume NOTIFY progressChanged)
	// Each stage's kind at the same place (NowPlaying::stage_kinds): what the page "now playing"
	// leads to from a step ("eq", "resample", "level" ...; "" for none).
	Q_PROPERTY(QStringList pathKinds READ pathKinds NOTIFY progressChanged)
	Q_PROPERTY(QString devicePath READ devicePath NOTIFY progressChanged)
	Q_PROPERTY(double volumeDb READ volumeDb NOTIFY progressChanged)
	Q_PROPERTY(int repeat READ repeat NOTIFY progressChanged)
	Q_PROPERTY(bool shuffle READ shuffle NOTIFY queueChanged)
	Q_PROPERTY(int shuffleMode READ shuffleMode NOTIFY queueChanged)         // 0 off, 1 tracks, 2 albums
	Q_PROPERTY(bool stopAfter READ stopAfter NOTIFY progressChanged)
	Q_PROPERTY(int levelMode READ levelMode NOTIFY progressChanged)          // 0 off, 1 by tracks, 2 by albums, 3 automatic
	Q_PROPERTY(double levelTarget READ levelTarget NOTIFY progressChanged)   // how loud, in LUFS: -23, -18 or -14
	// Pre-emphasis undone where a disc or its sheet says the music was mastered with it (on by default).
	Q_PROPERTY(bool deemphasis READ deemphasis NOTIFY progressChanged)
	// The end of a track laid over the beginning of the next (0: off), and whether also between
	// tracks of one album; kept in the state file, not per output (it is about the music).
	Q_PROPERTY(double crossfade READ crossfade NOTIFY progressChanged)
	Q_PROPERTY(bool crossfadeWithinAlbums READ crossfadeWithinAlbums NOTIFY progressChanged)
	// Another speed and pitch (engine/speed.h), for everything but stations; kept between starts.
	// `speedPossible`: this build has what it takes (Rubber Band). `speedWords`: the setting in a
	// sentence ("" as recorded). Talk (an audiobook, a podcast: engine/speed.h, is_talk) has a
	// speed of its own (`talkSpeed`, `talkWords`); `talkNow`: what plays is talk. `speedShort`:
	// for the bar, the setting of the kind that plays, on, or the one toggleSpeed() brings back
	// ("" if none). The keys, the bar and MPRIS change the speed of the kind that plays.
	Q_PROPERTY(double talkSpeed READ talkSpeed NOTIFY progressChanged)
	Q_PROPERTY(bool talkSpeedOn READ talkSpeedOn NOTIFY progressChanged)
	Q_PROPERTY(QString talkWords READ talkWords NOTIFY progressChanged)
	Q_PROPERTY(bool talkNow READ talkNow NOTIFY progressChanged)
	Q_PROPERTY(double speed READ speed NOTIFY progressChanged)
	Q_PROPERTY(double pitch READ pitch NOTIFY progressChanged)
	Q_PROPERTY(bool speedOn READ speedOn NOTIFY progressChanged)
	Q_PROPERTY(bool speedPossible READ speedPossible CONSTANT)
	Q_PROPERTY(QString speedWords READ speedWords NOTIFY progressChanged)
	Q_PROPERTY(QString speedShort READ speedShort NOTIFY progressChanged)
	Q_PROPERTY(QStringList eqProfiles READ eqProfiles NOTIFY eqChanged)
	Q_PROPERTY(QString eqName READ eqName NOTIFY eqChanged)
	// The profile in use, for changing it: its filters as a list (kind in words, hz, gain in dB,
	// q, and whether the kind has a gain), and by how much it is played lower.
	Q_PROPERTY(RowModel* eqBands READ eqBands CONSTANT)
	Q_PROPERTY(double eqLowered READ eqLowered NOTIFY eqEdited)
	Q_PROPERTY(bool eqUnkept READ eqUnkept NOTIFY eqEdited)
	Q_PROPERTY(bool mono READ mono NOTIFY progressChanged)
	Q_PROPERTY(int crossfeed READ crossfeed NOTIFY progressChanged)          // 0 off, 1 light, 2 medium, 3 strong
	// How channels are mixed down where the output lacks loudspeakers (engine/downmix.h): the
	// centre's and the surrounds' levels in dB (-100: left out), and the bass channel mixed in.
	Q_PROPERTY(double mixCentre READ mixCentre NOTIFY progressChanged)
	Q_PROPERTY(double mixSurrounds READ mixSurrounds NOTIFY progressChanged)
	Q_PROPERTY(bool mixLfe READ mixLfe NOTIFY progressChanged)
	// How DSD is made into PCM where it has to be (engine/dsd_to_pcm.h): 0 standard, 1 steep,
	// 2 wide; and whether 6 dB up (the SACD reference level at full scale).
	Q_PROPERTY(int dsdFilter READ dsdFilter NOTIFY progressChanged)
	Q_PROPERTY(bool dsdUp READ dsdUp NOTIFY progressChanged)
	Q_PROPERTY(int toDsd READ toDsd NOTIFY progressChanged)                 // 0 off, or 64, 128, 256, 512
	// DSD made anew as DSD where it would become PCM on the way (Player::set_dsd_stays); kept with the output.
	Q_PROPERTY(bool dsdStays READ dsdStays NOTIFY progressChanged)
	Q_PROPERTY(QString toDsdNow READ toDsdNow NOTIFY progressChanged)
	// What the settings of the Sound part do to what plays now, where they do nothing to it or it
	// would not be plain (a station plays at its own level and speed and fades into nothing):
	// a sentence under "level", "speed", "crossfade" and "noiseShaping", for each that is set.
	Q_PROPERTY(QVariantMap soundNow READ soundNow NOTIFY progressChanged)
	Q_PROPERTY(bool upsampling READ upsampling NOTIFY progressChanged)
	Q_PROPERTY(QString upsampleTo READ upsampleTo NOTIFY progressChanged)    // upsample_to_text(): "highest", "2x" .. "16x", "192k", "192k,any", "=192k"
	Q_PROPERTY(int modulator READ modulator NOTIFY progressChanged)         // for everything as DSD: 0 the one that looks ahead (where the computer keeps up), 7 or 5 the plain one of that order
	// Dolby and DTS streams to a receiver as the file has them (where the output says its receiver
	// decodes them), or decoded here; and what that means for what plays now.
	Q_PROPERTY(bool streams READ streams NOTIFY progressChanged)
	Q_PROPERTY(QString streamsNow READ streamsNow NOTIFY progressChanged)
	Q_PROPERTY(int filter READ filter NOTIFY progressChanged)               // 0 sharp, 1 sharp with its ringing behind, 2 gentle, 3 gentle with its ringing behind, 4 sharp halfway between, 5 apodizing (ResampleFilter)
	Q_PROPERTY(QStringList corrections READ corrections NOTIFY correctionChanged)
	Q_PROPERTY(QString correctionName READ correctionName NOTIFY correctionChanged)
	Q_PROPERTY(RowModel* queue READ queue CONSTANT)
	Q_PROPERTY(int currentIndex READ currentIndex NOTIFY trackChanged)
	Q_PROPERTY(QString message READ message NOTIFY messageChanged)
	// What the message leads to, where it leads somewhere: "report" (the report about the output
	// in use, where what interrupted the sound is counted); "" for nothing.
	Q_PROPERTY(QString messageAction READ messageAction NOTIFY messageActionChanged)
	// Named sets of the output's sound settings, kept for every output and taken by the one in use
	// (playback_presets.cpp): ReplayGain and its target, the equaliser, the correction filter, crossfeed, the downmix's
	// levels, DSD made into PCM, the resampling filter, upsampling, everything as DSD with its
	// modulator, and DSD that stays DSD. What belongs to a device is never part of one: whether its
	// DAC understands DSD over PCM, its own volume, a receiver's streams, AirPlay's delay. Each:
	// {name, inUse, changes (words: what using it would change), missing (words: what it names
	// that is not kept here, and is switched off instead)}.
	Q_PROPERTY(QVariantList presets READ presets NOTIFY presetsChanged)
	Q_PROPERTY(QString presetName READ presetName NOTIFY presetsChanged)       // the one the settings are now; "" for none
	// What interrupted the sound on the output in use, counted since a time it says (Interruption in
	// player.h): {since (ms since the epoch), sinceText, output, ranDry (times), ranDrySeconds,
	// underruns, carriedOn, failed, lines (the newest first, at most 20)}.
	Q_PROPERTY(QVariantMap diagnostics READ diagnostics NOTIFY diagnosticsChanged)
	Q_PROPERTY(bool opening READ opening NOTIFY openingChanged)
	// The words of the song that is shown (library/lyrics.h), a moment after the track: each
	// line with `text` and `at`, the second it is sung at (below 0: nobody says). `lyricLine`
	// is the line being sung, -1 for none.
	Q_PROPERTY(QVariantList lyrics READ lyrics NOTIFY lyricsChanged)
	Q_PROPERTY(bool lyricsTimed READ lyricsTimed NOTIFY lyricsChanged)
	Q_PROPERTY(QString lyricsFrom READ lyricsFrom NOTIFY lyricsChanged)
	Q_PROPERTY(int lyricLine READ lyricLine NOTIFY lyricLineChanged)
	// How much later (or, below 0, sooner) than its file says the lines of this song are taken to
	// be sung, in seconds: the listener's to set where a file's times are off; kept per track.
	// The times in `lyrics` have it in them already.
	Q_PROPERTY(double lyricsShift READ lyricsShift NOTIFY lyricsChanged)

public:
	SoundPictures* sound() { return sound_; }
	const std::shared_ptr<arietta::Tap>& tap() const { return tap_; }
	// `state_file`: where the queue and the settings of the bar are kept between starts; empty: nowhere.
	Playback(LibraryStore* library, const QString& state_file = {}, const OutputChoice& output = {}, QObject* parent = nullptr);
	~Playback() override;
	arietta::Session& session() { return *session_; }
	// What is being heard: the track, which entry of the queue it is, and the second of the track
	// the music is at this instant. False: nothing plays.
	bool heardTrack(arietta::TrackRef* ref, qint64* entry, double* seconds) const;

	bool playing() const { return state_.playing; }
	// Nothing plays, but there is a place to go on from: the bar shows it, and "play" continues there.
	bool waiting() const { return !state_.playing && state_.resume >= 0; }
	bool paused() const { return state_.paused; }
	// Where the music is; just after a seek, the place asked for until the session says it is there
	// (its reports come four times a second, and the bar went back to the old place meanwhile).
	double position() const { return seek_target_ >= 0 ? seek_target_ : state_.playing ? state_.position : state_.resume_seconds; }
	double duration() const { return state_.playing ? state_.duration : waiting() ? state_.queue[(size_t)state_.resume].seconds : 0; }
	qint64 entryId() const { return shown_entry_; }
	bool live() const { return live_; }
	// The album's picture as a file, for the desktop (its media widget, its notes). With a
	// folder for small copies named (setCoverCopies), it is such a copy, of any picture an
	// album has, and comes a moment after the track (`coverFileChanged`); without one, the
	// image file beside the music, if that is where the picture is.
	QString coverFile() const { return cover_file_; }
	void setCoverCopies(const QString& folder) {
		cover_copies_ = folder;
		std::lock_guard lock(pictures_from_->mutex);
		pictures_from_->copies = folder;
	}
	// Where the albums' pictures come from, for an output that shows them on a player (asked on its threads).
	struct PicturesFrom {
		std::string library;
		std::mutex mutex;
		QString copies;                        // the folder of the small copies
	};
	QString title() const { return title_; }
	QString artist() const { return artist_; }
	QString albumTitle() const { return album_title_; }
	qint64 albumId() const { return album_id_; }
	qint64 trackId() const { return track_id_; }
	QString discId() const { return disc_id_; }
	int discTrack() const { return disc_track_; }
	QString cover() const { return cover_; }
	QVariantMap waitingSong() const;
	QString sourceText() const { return source_text_; }
	QString sourceWords() const;
	QString pathText() const { return QString::fromStdString(state_.now.output_path); }
	QString notLevelled() const;
	QStringList pathStages() const;
	QString ownVolume() const;
	QStringList pathKinds() const;
	QString devicePath() const;
	QString pathWords() const;
	// What reaches the device is what is in the file (the engine says so, see NowPlaying::exact):
	// bit-perfect PCM, and DSD that goes out as DSD. The mark's two bars are lit for it.
	bool bitPerfect() const { return state_.playing && state_.now.exact; }
	QString pathShort() const;
	QString pathDevice() const { return state_.playing ? QString::fromStdString(state_.now.device) : QString(); }
	QString exactWhy() const;
	QVariantMap straight() const { return straight_; }
	Q_INVOKABLE void goStraight();
	// For tests: instead of asking the system; and as if the sound system applied this volume (below 0: what it does apply).
	void setDirectWay(std::function<arietta::DeviceCaps(const std::string&)> way, double system_gain = -1);
	QString exactReason() const;     // exactWhy() without what is said of levelling
	double volumeDb() const { return state_.volume_db; }
	int repeat() const { return (int)state_.repeat; }
	bool shuffle() const { return state_.shuffle; }
	int shuffleMode() const { return (int)state_.shuffle_mode; }
	bool stopAfter() const { return state_.stop_after; }
	int levelMode() const { return (int)state_.level; }
	double levelTarget() const { return state_.level_target; }
	bool deemphasis() const { return state_.deemphasis; }
	Q_INVOKABLE void setDeemphasis(bool on);
	double crossfade() const { return state_.crossfade.seconds; }
	bool crossfadeWithinAlbums() const { return state_.crossfade.within_albums; }
	Q_INVOKABLE void setCrossfade(double seconds, bool withinAlbums);
	double talkSpeed() const { return state_.talk_speed.speed; }
	bool talkSpeedOn() const { return state_.talk_speed.on(); }
	QString talkWords() const;
	bool talkNow() const;
	double speed() const { return state_.speed.speed; }
	double pitch() const { return state_.speed.semitones; }
	bool speedOn() const { return state_.speed.on(); }
	bool speedPossible() const;
	QString speedWords() const;
	QString speedShort() const;
	// Seconds of the track per second heard: the speed, where it applies to what plays.
	double pace() const;
	// The music's speed and pitch; the speed of talk; the speed of the kind that plays.
	Q_INVOKABLE void setSpeed(double speed);
	Q_INVOKABLE void setPitch(double semitones);
	Q_INVOKABLE void setTalkSpeed(double speed);
	Q_INVOKABLE void setSpeedNow(double speed);
	// One step faster (1) or slower (-1) along the usual speeds (1.1, 1.25, 1.5 ...): of the kind
	// that plays, or of music or talk; `said`: by a key.
	Q_INVOKABLE void stepSpeed(int direction, bool said = false);
	Q_INVOKABLE void stepSpeedOf(bool talk, int direction, bool said = false);
	// Back to as recorded, and again to the speed and pitch set before, for the kind that plays.
	Q_INVOKABLE void toggleSpeed(bool said = false);
	Q_INVOKABLE void setLevelTarget(double lufs);
	// Everything equally loud, and how. Kept between starts; while it is on, the library measures new music by itself.
	Q_INVOKABLE void setLevelMode(int mode);
	// The equaliser. Its profiles are text files as Equalizer APO and AutoEq write them, kept in
	// a folder beside the library; one of them is in use, or none.
	QStringList eqProfiles() const;
	QString eqName() const { return eq_name_; }
	// Takes a profile's file in and switches it on. False (and a word in `message`) if it holds no filters.
	Q_INVOKABLE bool importEq(const QUrl& file);
	// Keeps a profile's text among the profiles under `name` (or "name 2" and so on: never in the
	// place of one that is kept) and switches it on; the name it is kept under, or "" with a word in
	// `message`. `passed_over`: lines of filters of no kind known here, which are said.
	QString keepEqText(const QString& name, const QByteArray& bytes, int passed_over = 0);
	Q_INVOKABLE void chooseEq(const QString& name);               // "": none
	Q_INVOKABLE void removeEq(const QString& name);
	// Another name for a profile (a file called just "ParametricEQ.txt" gets its folder's name,
	// which says nothing if that folder is the desktop). False, and a word in `message`, if the
	// name is none or taken.
	Q_INVOKABLE bool renameEq(const QString& name, const QString& to);
	// Changing the profile in use. Its curve: the level in dB at `points` frequencies from
	// 20 Hz to 20 kHz, evenly spread by pitch (without the lowering).
	RowModel* eqBands() { return &eq_bands_; }
	double eqLowered() const;
	Q_INVOKABLE QVariantList eqCurve(int points) const;
	// The curve of a kept profile by its name (the one in use as it is now, changes not kept
	// included), from 20 Hz to 20 kHz in `points` steps of equal ratio; empty where there is none.
	Q_INVOKABLE QVariantList eqCurveOf(const QString& name, int points) const;
	// One filter anew. `hear`: what plays goes through the profile as it is now (heard at once,
	// with the short gap of a seek); without it only the list and the curve change, for as
	// long as something is being dragged.
	// **Changing a profile writes nothing down.** What is changed is heard, and stays a
	// change that is not kept (`eqUnkept`) until the listener says "Keep" (keepEq: the
	// profile's file is written) or "As it was" (revertEq: back to what the file says). The
	// first version wrote the file at every change; trying a few things on a profile that
	// had been loaded changed it for good without asking.
	Q_INVOKABLE void setEqBand(int row, const QString& kind, double hz, double gain, double q, bool hear = true);
	Q_INVOKABLE void hearEq();
	Q_INVOKABLE void keepEq();
	Q_INVOKABLE void revertEq();
	bool eqUnkept() const;
	Q_INVOKABLE void addEqBand();
	Q_INVOKABLE void removeEqBand(int row);                       // not the last one: a profile has a filter
	Q_INVOKABLE QString nextEqKind(const QString& kind) const;    // the kinds in turn: bell, low shelf, high shelf, high-pass, low-pass, notch
	// A profile of one's own making (one filter that changes nothing, to begin with), and a
	// copy of one under another name: both are in use at once. False if the name is none or taken.
	// A copy of the profile in use is a copy of it as it is heard: changes that are not kept
	// go into the copy, and the profile itself stays as its file has it.
	Q_INVOKABLE bool newEq(const QString& name);
	Q_INVOKABLE bool copyEq(const QString& name, const QString& to);
	// Crossfeed for headphones (see engine/crossfeed.h). Kept between starts.
	int crossfeed() const;
	Q_INVOKABLE void setCrossfeed(int strength);
	bool mono() const { return mix_levels_.mono; }
	Q_INVOKABLE void setMono(bool on);
	double mixCentre() const { return mix_levels_.centre_db; }
	double mixSurrounds() const { return mix_levels_.surround_db; }
	bool mixLfe() const { return mix_levels_.lfe; }
	Q_INVOKABLE void setMixLevels(double centre, double surrounds, bool lfe);
	int dsdFilter() const { return (int)dsd_to_pcm_.filter; }
	bool dsdUp() const { return dsd_to_pcm_.gain_db > 0; }
	Q_INVOKABLE void setDsdToPcm(int filter, bool up);
	// Everything as DSD (Player::set_dsd_output): PCM is made into DSD64, DSD128 or DSD256 on its
	// way out. Kept between starts.
	int toDsd() const { return to_dsd_; }
	Q_INVOKABLE void setToDsd(int multiple);
	bool dsdStays() const { return dsd_stays_; }
	Q_INVOKABLE void setDsdStays(bool on);
	// What that means for the track that plays, in a sentence (the setting does nothing to DSD
	// that goes out as it is, and a listener who plays such a file sees the buttons do nothing).
	// Empty while the setting is off or nothing plays.
	QString toDsdNow() const;
	QVariantMap soundNow() const;
	// Upsampling (PCM at the output's highest rate that is a power of two times the file's) and
	// the filter wherever Arietta changes the sample rate (see engine/resampler.h). Kept
	// between starts, for each output its own.
	bool upsampling() const { return upsampling_; }
	bool streams() const { return streams_; }
	QString streamsNow() const;
	Q_INVOKABLE void setStreams(bool on);
	Q_INVOKABLE void setUpsampling(bool on);
	int filter() const { return (int)filter_; }
	Q_INVOKABLE void setFilter(int filter);
	// Which rate upsampling goes to (engine/device_caps.h, UpsampleTo), in its words; words that
	// say nothing it knows are "highest". Kept with each output.
	QString upsampleTo() const { return upsample_to_; }
	Q_INVOKABLE void setUpsampleTo(const QString& words);
	// The modulator of everything as DSD (Session::set_dsd_output). Kept with each output.
	int modulator() const { return modulator_; }
	Q_INVOKABLE void setModulator(int order);
	// Correction filters (see engine/correction.h): each is a folder of the files it came as,
	// beside the library; one of them is in use, or none.
	QStringList corrections() const;
	QString correctionName() const { return correction_name_; }
	// Takes the files of one correction in (a file for all channels, a file per channel, the
	// same for other sample rates) and switches it on. False, and a word in `message`, if they
	// are no filter or do not go together.
	Q_INVOKABLE bool importCorrection(const QList<QUrl>& files);
	Q_INVOKABLE void chooseCorrection(const QString& name);       // "": none
	Q_INVOKABLE void removeCorrection(const QString& name);
	Q_INVOKABLE bool renameCorrection(const QString& name, const QString& to);
	RowModel* queue() { return &queue_; }
	RowModel* outputs() { return &outputs_; }
	QString outputKind() const { return output_.kind; }
	QString outputName() const { return output_.name; }        // where it was kept with one
	QString outputId() const { return output_.id; }
	bool dop() const { return output_.dop; }
	QString dopFor() const { return !output_.dop ? QString() : output_.dop_name.isEmpty() ? output_.dop_for : output_.dop_name; }
	bool cardVolume() const { return output_.card_volume; }
	double airplayDelay() const { return output_.delay; }
	int sentAtMost() const { return output_.at_most; }
	QString tracksSent() const { return output_.tracks; }
	QString sentLess() const;
	bool listingOutputs() const { return listing_; }
	// Finds out which outputs there are (in a thread of its own; `outputs` is filled when it is done).
	Q_INVOKABLE void listOutputs();
	// Another output. What is playing goes on there from where it is.
	Q_INVOKABLE void chooseOutput(const QString& kind, const QString& id);
	// A report about the output in use, for whoever looks into a fault on it: what Arietta, the
	// sound system and the driver say of the device (engine/output_report.h), and what the app
	// plays now and how. Made in a thread of its own; `report` holds it when it is done. Names
	// no music (no titles, no files): the listener reads it before handing it on.
	Q_INVOKABLE void makeReport();
	Q_INVOKABLE void copyReport(bool events = false) const;
	Q_INVOKABLE bool saveReport(const QUrl& file, bool events = false);
	Q_INVOKABLE void clearEvents();
	QString eventsText() const;
	QString report() const { return report_; }
	bool reporting() const { return reporting_; }
	// A silent check of the output in use (engine/device_check.h): digital silence in every format
	// and at every rate it says it takes, and what really happened. Only while nothing plays: the
	// session lets go of the device meanwhile (it is made anew on no output, with the queue and
	// the settings), and takes it again afterwards. `dsd`: native DSD too, and DSD over PCM where
	// the output is said to understand it. Lines come into `check` as the check goes on.
	Q_INVOKABLE void checkOutput(bool dsd);
	Q_INVOKABLE void stopCheck() { check_stop_ = true; }
	Q_INVOKABLE void copyCheck() const;
	QString check() const { return check_; }
	bool checking() const { return checking_; }
	bool checkable() const;            // a device of this computer's own (not a player on the network, not "no sound")
	// The bit-perfect self-test of the output in use (engine/self_test.h): a pattern played through
	// it with the settings music plays with, recorded back from `capture` (one of `captures`: ""
	// is the sound system's monitor of the output), and what became of it. It is heard: the page
	// says so before it is started. Otherwise as checkOutput: only while nothing sounds, the
	// session letting go of the device meanwhile; lines come into `check`.
	Q_INVOKABLE void selfTest(const QString& capture);
	bool selfTesting() const { return checking_ && self_testing_; }
	// What the output's sound can be recorded back from: [{ value, text, note }], looked for in a
	// thread of its own (lookForCaptures) for the output in use.
	Q_INVOKABLE void lookForCaptures();
	QVariantList captures() const { return captures_; }
	bool capturesKnown() const { return captures_known_; }
	// A player on the network that was not found by asking around (a firewall on this computer
	// commonly lets no answers in): by its address ("192.168.1.20") or that of its description.
	// Looked for in a thread of its own; then it is in the list of outputs, and kept there.
	Q_INVOKABLE void addPlayer(const QString& where);
	Q_INVOKABLE void forgetPlayer(const QString& description);
	// Pairs this Arietta with the endpoint of its own that waits for its figures (`toPair`), else
	// the one in use, by the six figures the endpoint shows (engine/endpoint_output.h); once,
	// after which it plays there.
	Q_INVOKABLE void pairEndpoint(const QString& figures);
	bool pairing() const { return pairing_; }
	QVariantMap toPair() const { return to_pair_; }
	// Whether listing the outputs asks the network who is there. Off unless the app switches it
	// on: a test or a picture of the app sends nothing out.
	void setLookForPlayers(bool on) { look_for_players_ = on; }
	// The outputs found, `done` once the players on the network have answered too; `all_asked`: they were asked at all (listOutputs; tests).
	void showOutputs(const QVector<QVariantList>& rows, bool done, bool all_asked = true);
	// Said of the default output, it holds for the device the music goes to now (the system's
	// default, where nothing plays), and for another when it is said again.
	Q_INVOKABLE void setDop(bool dop);
	Q_INVOKABLE void setCardVolume(bool on);
	Q_INVOKABLE void setAirplayDelay(double seconds);
	// What the player on the network or Cast device in use is sent at the most: 96 (kHz, 24 bits), 48 (16 bits), or
	// 0, as the music has it. Kept with the output; what plays goes on from its place. Chosen again, it is as if
	// nothing had been sent to that player before: what it did not play is tried anew.
	Q_INVOKABLE void setSentAtMost(int khz);
	Q_INVOKABLE void setTracksSent(const QString& how);
	int currentIndex() const { return state_.playing ? state_.current : state_.resume; }
	// What "play" begins with while nothing plays (the place kept in the queue), or nothing.
	const arietta::QueueItem* waitingEntry() const {
		return !state_.playing && state_.resume >= 0 && (size_t)state_.resume < state_.queue.size() ? &state_.queue[(size_t)state_.resume] : nullptr;
	}
	QString message() const { return message_; }
	QString messageAction() const { return message_action_; }
	QVariantList presets() const { return presets_view_; }
	QString presetName() const { return preset_in_use_; }
	QVariantMap diagnostics() const;
	// A preset of the settings of the output in use: kept as a new one (false, said, where the name
	// is taken), what is set now kept into one, used, renamed, taken away.
	Q_INVOKABLE bool keepPreset(const QString& name);
	Q_INVOKABLE void updatePreset(const QString& name);
	Q_INVOKABLE void usePreset(const QString& name);
	Q_INVOKABLE bool renamePreset(const QString& name, const QString& to);
	Q_INVOKABLE void removePreset(const QString& name);
	// A preset as a file, to take to another computer: its settings and the equaliser's profile it
	// names (the correction filter's files are said, not carried); and one taken in from such a
	// file, its profile kept as any imported one is (never in place of one kept), not used yet.
	Q_INVOKABLE bool exportPreset(const QString& name, const QUrl& file);
	Q_INVOKABLE bool importPreset(const QUrl& file);
	// Count what interrupts the sound on the output in use from now on.
	Q_INVOKABLE void countAgain();

	// An album from a place in it; with `otherForm` the multichannel form of a disc that has two.
	Q_INVOKABLE void playAlbum(qint64 album, int index = 0, bool otherForm = false);
	Q_INVOKABLE void queueAlbum(qint64 album, bool next = false, bool otherForm = false);
	// Every album of a page, one after the other: "all" (the albums page) or "artist" (the
	// albums of the artist that is open). `how`: 0 in the order shown, 1 the tracks at random,
	// 2 the albums at random, each whole and in its own order. Shuffling is set to match,
	// because that is what orders a queue: without this, shuffling by albums had nothing to
	// work on for a listener who plays albums from their pages (the queue is one album then,
	// and shuffling seemed to touch only the songs of the album playing).
	Q_INVOKABLE void playAlbums(const QString& which, int how);
	Q_INVOKABLE void playTracks(const QVariantList& tracks, int index = 0);
	// The tracks of the tracks page as it is narrowed and sorted: from a row on (`how` 0), or at random (1).
	Q_INVOKABLE void playShownTracks(int row, int how = 0);
	Q_INVOKABLE void queueTrack(qint64 track, bool next = false);
	Q_INVOKABLE void queueTracks(const QVariantList& tracks, bool next = false);
	// A folder (LibraryStore::openFolder says how one is named): its own tracks from one of
	// them on, or with `below` everything in it and under it.
	Q_INVOKABLE void playFolder(const QString& key, int row = 0, bool below = false);
	Q_INVOKABLE void queueFolder(const QString& key, bool next = false, bool below = true);
	// A playlist from one of its rows on; rows whose files are not there are passed over.
	// A station of internet radio (radio.h), by its address and the name it is known by.
	Q_INVOKABLE void playStation(const QString& url, const QString& name);
	Q_INVOKABLE void queueStation(const QString& url, const QString& name, bool next = false);
	// From the entry `entry` of the playlist (its row where that is not known, or gone).
	Q_INVOKABLE void playPlaylist(qint64 playlist, int row = 0, qint64 entry = 0);
	Q_INVOKABLE void queuePlaylist(qint64 playlist, bool next = false);
	// The queue as it stands, as a new playlist; returns it (0 if the queue is empty).
	Q_INVOKABLE qint64 saveQueueAsPlaylist(const QString& name);
	// `leaveOutThere`: what is in the playlist already is not put in again.
	Q_INVOKABLE void addQueueToPlaylist(qint64 playlist, bool leaveOutThere = false);
	// How many entries of the queue are in the playlist already: {there, of}.
	Q_INVOKABLE QVariantMap queueAlreadyIn(qint64 playlist);
	// What a listener hands over from outside: files, folders, playlist files, cue sheets (see
	// library/open_paths.h). `how`: 0 plays it now in place of the queue, 1 puts it at the
	// queue's end, 2 behind what is being heard; 1 and 2 never start or interrupt anything.
	// Reading the files takes a moment and is done in a thread of its own (`opening`
	// meanwhile); `opened` says how many tracks came of it.
	Q_INVOKABLE void open(const QList<QUrl>& what, int how = 0);
	void openPaths(const QStringList& paths, int how = 0);
	// Files opened together in a file manager that starts the program once for each (Windows'
	// Explorer: several chosen and opened, or "Play with Arietta"): what comes within half a
	// second of the last is taken as one, in the order of the names (numbers as numbers), and
	// then opened as openPaths does. Played one by one, the last would take the others' place.
	void openTogether(const QStringList& paths, int how = 0);
	// The same things put into a playlist instead of the queue (at its end; what plays is not
	// touched). A file the library does not hold can be in a playlist too.
	Q_INVOKABLE void addToPlaylist(qint64 playlist, const QList<QUrl>& what);
	bool opening() const { return opening_; }
	QVariantList lyrics() const { return lyrics_list_; }
	bool lyricsTimed() const { return lyrics_.timed; }
	QString lyricsFrom() const { return QString::fromStdString(lyrics_.from); }
	int lyricLine() const { return lyric_line_; }
	double lyricsShift() const { return lyrics_shift_; }
	// The lines a little later (`by` above 0) or sooner; 0: as the file has them.
	Q_INVOKABLE void shiftLyrics(double by);
	// The song whose words are shown (false: none, or a station); and where words looked up
	// online are kept (lyrics_lookup.h). `lookForLyricsAgain` reads its words anew.
	bool lyricsRef(arietta::TrackRef& out) const;
	QString lyricsFolder() const { return lyrics_dir_; }
	void lookForLyricsAgain();
	// The words alone, for whatever shows text only (the desktop's media widget).
	QString lyricsText() const { return QString::fromStdString(lyrics_.plain()); }
	// Things about the app itself that are kept between starts with the queue (whether a note
	// is shown when a track begins, and the like): by name.
	Q_INVOKABLE QVariant setting(const QString& name, const QVariant& otherwise = {}) const;
	Q_INVOKABLE void setSetting(const QString& name, const QVariant& value);
	// Arietta ends: the queue and the place to go on from are kept, the session ends, and the track that
	// was being heard is said to everybody below, who must still be there (main.cpp). Nothing sounds
	// from then on.
	void endSession();
	// Told of every entry that was left after something of it was heard (in the window's thread),
	// whatever is kept of it in the record: for what sends it elsewhere (listenbrainz.h).
	// Whoever else is to be told of every entry left (ListenBrainz, the servers); an empty
	// function takes `who` off the list.
	void alsoWhenListened(const void* who, std::function<void(const arietta::Listened&)> f) {
		if (f) also_listened_[who] = std::move(f);
		else also_listened_.erase(who);
	}
	Q_INVOKABLE void playEntry(qint64 entry);
	Q_INVOKABLE void removeEntry(qint64 entry);
	Q_INVOKABLE void removeEntries(const QVariantList& entries);    // several chosen at once
	Q_INVOKABLE void moveEntry(qint64 entry, int to);
	Q_INVOKABLE void moveEntriesNext(const QVariantList& entries);  // behind what is heard, in their order
	Q_INVOKABLE void rateTracks(const QVariantList& tracks, int rating);   // 0 to 10; said in the bar
	Q_INVOKABLE void clearQueue();
	Q_INVOKABLE void togglePause();
	Q_INVOKABLE void next();
	Q_INVOKABLE void previous();
	Q_INVOKABLE void seek(double seconds);
	Q_INVOKABLE void setVolumeDb(double db);
	// Louder (1) or quieter (-1) by 3 dB over the slider's range, below -60 dB silent (the keys).
	Q_INVOKABLE void stepVolume(int direction);
	// `said`: asked for by a key, so the bar says what it is now (the words in the bar may be out of view).
	Q_INVOKABLE void cycleRepeat(bool said = false);
	// Silence, and the sound back at the level it had (a key: Ctrl+Shift+Down).
	Q_INVOKABLE void toggleMute();
	// What plays rated in whole marks, 0 to 5 (0 takes the rating away; a key: Ctrl+0 to Ctrl+5).
	Q_INVOKABLE void rateWhatPlays(int marks);
	Q_INVOKABLE void setRepeat(int repeat);
	Q_INVOKABLE void stop();
	bool saveState();
	bool saveForBackup();
	// The queue's file is written away from the window's thread (it may be a whole library):
	// this waits until what was handed over is on the disk (tests; the destructor does it too).
	void waitForQueueFile() { queue_pool_.waitForDone(); }
	// Something the listener must read, from outside this class (it stays until acknowledged).
	void tellListener(const QString& text) { say(text); }
	// Something only worth knowing, from outside this class (it goes by itself).
	void noteForListener(const QString& text) { note(text); }
	// What interrupted the sound, as the session says it (also for the tests, which have no device that runs dry).
	void interruptionHeard(const arietta::Interruption& what) { interrupted(what); }
	// Into the queue, at its end or behind what is heard, and said in the bar: the queue is
	// elsewhere on the screen, and without a word nothing seems to have happened.
	void toQueue(std::vector<arietta::QueueItem> items, bool next);
	// A new queue made elsewhere (a disc's tracks), playing from `first`.
	void playItems(std::vector<arietta::QueueItem> items, size_t first);
	// Another number after each time the listener chose what plays, or silence: an order that takes a while is given up then.
	quint64 choices() const { return choices_; }
	// New names for entries in the queue (a disc's, looked up after it was queued); see Session::rename.
	void renameEntries(const std::function<bool(arietta::QueueItem&)>& change);
	// The picture of the tracks whose path is `path` (a disc's: they are of no album of the
	// library): a file, shown and given to the desktop while one of them plays. "": none.
	void setPictureOf(const QString& path, const QString& file);
	// The picture kept for a disc, by the disc's id: asked for a track of a CD nothing was said of (after a
	// start its queue is there before the drive was looked at, or the disc is in no drive).
	void setDiscPictures(std::function<QString(const QString& disc)> kept);
	Q_INVOKABLE void toggleShuffle();
	// 0 off, 1 single tracks, 2 whole albums.
	Q_INVOKABLE void setShuffleMode(int mode);
	// Off, single tracks, whole albums (each in its own order), and off again.
	Q_INVOKABLE void cycleShuffle(bool said = false);
	// Stop when the track being heard has ended; holds for one stop.
	Q_INVOKABLE void toggleStopAfter();
	Q_INVOKABLE void dismissMessage();
	// How long a message that is only worth knowing stays, in milliseconds; 0 (as it is): by
	// its length, eight to twenty seconds. For the tests, which do not wait that long.
	void setNoteTime(int ms) { note_time_ = ms; }

signals:
	void pairingChanged();
	void trackChanged();
	void progressChanged();
	void queueChanged();
	void messageChanged();
	void straightChanged();
	void statusChanged();              // playing or paused, repeat, volume: what the desktop is told about
	void outputChanged();
	void sentLessChanged();
	void outputsListed();
	void reportChanged();
	void eventsChanged();
	void checkChanged();
	void capturesChanged();
	void eqChanged();
	void eqEdited();
	void correctionChanged();
	void coverFileChanged();
	void openingChanged();
	void lyricsChanged();
	void lyricLineChanged();
	void opened(int tracks);
	void settingChanged(const QString& name);
	void presetsChanged();
	void messageActionChanged();
	void diagnosticsChanged();

protected:
	bool eventFilter(QObject* watched, QEvent* event) override;

private:
	double unmuted_db_ = 1;            // the level before toggleMute() silenced it (1: none)
	arietta::SpeedSetting speed_back_, talk_back_;   // what toggleSpeed() brings back for music, for talk (as recorded: nothing)
	const arietta::SpeedSetting& speedOf(bool talk) const { return talk ? state_.talk_speed : state_.speed; }
	void changeSpeed(const arietta::SpeedSetting& to, bool said, bool talk = false);
	QString speedWordsOf(const arietta::SpeedSetting& s) const;
	// A new queue from `first`, where that track goes on from where the listener left it, if
	// it is a long one (library.h: going_on_from) and the setting "goOn" says so; the bar says
	// that it does. Not where the first track is not one the listener chose (`chosen` false:
	// the library or a list at random, or "Play all", which begins with whatever comes first).
	void start(std::vector<arietta::QueueItem> items, size_t first, bool chosen = true);
	double goOnFrom(const arietta::QueueItem& item);
	void sayGoingOn(const arietta::QueueItem& item, double from);
	// The equaliser, crossfeed, the correction filter and "everything as DSD" belong to the output
	// in use: headphones on one output and loudspeakers on another each keep their own. What is
	// set now, as it is written down; and the same taken up again (nothing named: all off).
	QJsonObject settingsOfOutput() const;
	void takeSettingsOfOutput(const QJsonObject& settings);
	void lookForStraightWay();
	void offerStraightWay(const QVariantMap& offer);
	static QString outputKey(const OutputChoice& output) { return output.kind + QLatin1Char(':') + output.id; }
	QJsonObject per_output_;           // what each output was last set to, by outputKey()
	QString queueFile() const;         // where the queue is kept: a file of its own beside the state file
	std::map<const void*, std::function<void(const arietta::Listened&)>> also_listened_;
	uint64_t queue_handed_ = 0;        // which queue was last handed to the writer (SessionState::queue_version)
	void writeQueueFile();             // in queue_pool_: the newest queue handed over, to its file
	std::mutex queue_file_m_;
	std::optional<std::vector<arietta::QueueItem>> queue_to_write_;   // handed over, not taken yet
	std::atomic<bool> queue_unwritten_{false};   // a write failed: hand the queue over again
	QString sent_less_;                // `sentLess`, as it was last said
	QJsonArray players_;               // network players the listener added by address: "name", "description"
	// Looks at an address on the network (addPlayer, lookAtEndpoint): a device that does not answer
	// takes seconds, an address nobody has some twenty. Each has a thread of its own, so another is
	// begun without a wait for the one before; all are given up when the session ends (net::GiveUp).
	struct Look {
		quint64 number = 0;
		QString where;             // the address typed, of a player being added
		std::atomic<bool> give_up{false};
		bool answered = false;     // what it found was handed to the window's thread
		std::thread thread;
	};
	std::vector<std::unique_ptr<Look>> looks_;
	quint64 looks_begun_ = 0, newest_add_ = 0, newest_endpoint_look_ = 0;
	// `look` runs in the thread; what it returns is carried out in the window's, with the look's
	// number, unless Arietta ends. Gives that number.
	quint64 beginLook(const QString& where, std::function<std::function<void(quint64 number)>()> look);
	void giveUpLooks();
	std::thread pairer_;
	bool pairing_ = false;
	QVariantMap to_pair_;
	void lookAtEndpoint(const QString& id, const QString& name);
	QString endpoint_keys_;      // this Arietta's id and the keys of the endpoints paired with, beside the library
	// A name the listener typed, as a name for a file: none if it would not do.
	QString nameForKeeping(const QString& typed);
	void wake();                       // from any thread: have the window's thread look at the session
	void sync();
	// Something for the listener to read, in the bar above what plays. What went wrong stays
	// until it is acknowledged or something newer is said; what is only worth knowing (`note`)
	// goes by itself after the time it takes to read it.
	void say(const QString& text);
	bool busyChecking(bool changing = false);   // says why and is true while the output is checked
	void note(const QString& text);
	QTimer message_timer_;
	QString message_action_;
	// Presets (playback_presets.cpp): kept as [{name, settings}]; the one last used for the output
	// in use (kept with its settings as "preset"); what is shown of them, made anew when it changes.
	QJsonArray presets_;
	QString preset_taken_, preset_in_use_;
	QVariantList presets_view_;
	void refreshPresets();
	QJsonObject currentPreset() const;
	QJsonObject presetOf(const QString& name) const;
	QStringList presetChanges(const QJsonObject& from, const QJsonObject& to) const;
	QStringList presetMissing(const QJsonObject& settings) const;
	QString keptEqAs(const QString& name, const QByteArray& bytes);   // keepEqText without choosing it
	// What interrupted the sound, as the session said it, and since when each output is counted.
	struct Interrupted {
		qint64 at = 0;                     // ms since the epoch
		int kind = 0;                      // Interruption::Kind
		double seconds = 0;
		quint64 count = 1;
		QString why, output;               // the output by outputKey()
	};
	std::vector<Interrupted> interrupted_;
	QHash<QString, qint64> counted_since_;
	void interrupted(const arietta::Interruption& what);
	QString interruptionsText() const;   // for the report
	QTimer together_timer_;
	QMap<int, QStringList> together_;   // files opened together, by how, not yet handed on
	QTimer retranslate_;            // another language: the words made here, asked for again
	int note_time_ = 0;

	LibraryStore* library_;
	std::shared_ptr<PicturesFrom> pictures_from_ = std::make_shared<PicturesFrom>();
	// The copy of what is heard (engine/tap.h): every session's output hands it on, from one to the next.
	std::shared_ptr<arietta::Tap> tap_ = std::make_shared<arietta::Tap>();
	SoundPictures* sound_ = nullptr;
	std::unique_ptr<arietta::Session> session_;
	std::shared_ptr<arietta::DefaultDevice> default_device_;   // the session's output says there which device "the default" is
	arietta::SessionState state_;
	RowModel queue_;
	void restoreState();
	void makeSession(bool silent = false);
	void changeOutput(const OutputChoice& to);
	bool takeDop(OutputChoice& to, const QJsonObject& kept) const;
	void noteDopDevice();

	OutputChoice output_;
	QString kept_output_id_;           // the id the output had in the state file, where it is known under another now
	RowModel outputs_;
	bool listing_ = false;
	bool look_for_players_ = false;    // ask the network who is there when outputs are listed (the app does; tests and pictures do not)
	std::thread lister_;
	std::atomic<bool> give_up_listing_{false};
	std::thread reporter_;
	QString report_;
	QString event_filter_;
	QStringList events_;  // bounded, oldest first, no file names or free-form driver messages
	void recordEvent(const QString& event);
	void recordChanges(const arietta::SessionState& was);
	bool reporting_ = false;
	std::thread checker_;
	QString check_;
	bool checking_ = false;
	bool self_testing_ = false;
	std::atomic<bool> check_stop_{false};
	std::thread capture_lister_;
	QVariantList captures_;
	bool captures_known_ = false;      // looked for at least once (until then "nothing" is not said)
	bool closing_ = false;             // the session has ended or is about to: nothing posted from a thread may make another
	bool ended_ = false;               // endSession() has run: the queue and place kept stay as they were then
	// The session made anew on the same output (`silent`: on none), with what plays, the queue
	// and the settings carried over; what was playing goes on unless it is silent.
	void remakeSession(bool silent);

	QString title_, artist_, album_title_, cover_, cover_file_, source_text_, message_, state_file_;
	bool live_ = false;
	qint64 album_id_ = 0, track_id_ = 0, shown_entry_ = 0;
	bool state_dirty_ = false;
	bool keep_nothing_ = false;                  // a state file that could not be read nor set aside: never written over
	QString eq_dir_, eq_name_;
	std::shared_ptr<const arietta::EqProfile> eq_;
	arietta::EqProfile eq_edit_;       // the profile in use as it is being changed
	arietta::EqProfile eq_kept_;       // ... and as its file has it
	void eqDraftChanged();
	RowModel eq_bands_;
	void showEqBands();
	QString correction_dir_, correction_name_;
	std::shared_ptr<const arietta::Correction> correction_;
	arietta::CrossfeedSetting crossfeed_;
	arietta::MixLevels mix_levels_;
	arietta::DsdConversion dsd_to_pcm_;
	int to_dsd_ = 0;
	bool dsd_stays_ = false;
	int modulator_ = 0;
	bool upsampling_ = false;
	QString upsample_to_ = QStringLiteral("highest");
	bool streams_ = true;
	arietta::ResampleFilter filter_ = arietta::ResampleFilter::Sharp;
	std::atomic<bool> waking_{false};

	// What was handed over and is still to be read, and the thread that reads it.
	struct OpenRequest {
		std::vector<std::string> paths;
		int how = 0;
		unsigned generation = 0;
		qint64 playlist = 0;           // not 0: for this playlist, not for the queue
	};
	QStringList pathsOf(const QList<QUrl>& what);
	void read(const QStringList& paths, int how, qint64 playlist);
	void takeOpened(const arietta::OpenedPaths& got, int how);
	void takeForPlaylist(const arietta::OpenedPaths& got, qint64 playlist);
	bool problemsSaid(const arietta::OpenedPaths& got);
	std::mutex open_mutex_;
	std::deque<OpenRequest> open_waiting_;
	bool open_busy_ = false;           // under the mutex: the thread is at work or about to be
	std::atomic<unsigned> open_generation_{0};
	quint64 choices_ = 0;
	std::atomic<bool> open_stop_{false};
	std::thread opener_;
	bool opening_ = false;
	QJsonObject settings_;

	// The words of the song shown. They are looked for in a thread of their own when another
	// file is shown (`lyrics_key_` names the one they are of), and the line being sung is
	// followed between the session's reports of the position, which come four times a second:
	// a timer waits for the next line's time, counted on from the last report.
	void relocateLyrics(const std::string& from, const std::string& to, const std::vector<arietta::TrackRef>& relative);
	void lookForLyrics(const arietta::TrackRef* ref);
	void followLyrics();
	arietta::Lyrics lyrics_;
	QVariantList lyrics_list_;
	std::string lyrics_key_;
	arietta::TrackRef lyrics_ref_;
	QString lyrics_dir_;
	double lyrics_shift_ = 0;
	void showLyrics();
	int lyric_line_ = -1;
	std::atomic<unsigned> lyrics_generation_{0};
	std::atomic<bool> lyrics_stop_{false};
	QThreadPool lyrics_pool_;
	QTimer lyric_timer_;
	QElapsedTimer since_position_;       // since the session last said where the music is
	double seek_target_ = -1;            // a place asked for that the session has not reported yet (-1: none)
	qint64 seek_entry_ = 0;              // ... in this entry of the queue
	QElapsedTimer seek_clock_;           // ... since then
	QHash<QString, QString> pictures_of_;   // setPictureOf
	std::function<QString(const QString&)> disc_picture_;     // setDiscPictures
	QString pictureOf(const arietta::QueueItem& q) const;
	const arietta::QueueItem* shownEntry() const;             // what the bar shows: heard, or waiting to go on
	void lookAtPictureShown();
	QString disc_id_;
	int disc_track_ = -1;
	QString cover_copies_, copy_file_, copy_of_;     // `copy_file_` is a copy of the picture at the address `copy_of_`
	void showCoverOfAlbum(const QString& address);
	QString sourceOfNow() const;
	QJsonObject kept_output_;          // the output chosen in the app, while another was named for this run alone
	arietta::Hearing heard_at_end_;             // what was heard of the entry the next start goes on with
	QThreadPool cover_pool_;           // makes the small copy of a picture, away from the window's thread
	QVariantMap straight_;
	QString straight_key_;             // the output and device it was asked for last
	arietta::DeviceCaps straight_device_;
	QElapsedTimer straight_since_;     // since when what plays would gain by it
	std::function<arietta::DeviceCaps(const std::string&)> direct_way_;
	double straight_gain_ = -1;
	QThreadPool straight_pool_;
	QThreadPool queue_pool_;           // writes the queue's file (one thread)
};
