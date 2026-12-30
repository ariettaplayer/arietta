// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/playback.h"

#include "app/cover_provider.h"

#include <algorithm>
#include <cmath>

#include <QBuffer>
#include <QCollator>
#include <QClipboard>
#include <QCoreApplication>
#include <QGuiApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QImage>
#include <QLocale>
#include <QPainter>
#include <QSaveFile>
#include <QRandomGenerator>
#include <QSysInfo>
#include <QTimer>
#include <cstdio>
#include <unordered_map>

#include "engine/radio.h"
#include "lyrics_lookup.h"
#include "engine_words.h"
#include "path_words.h"
#include "engine/dither.h"
#include "engine/bitstream.h"
#include "engine/cd_toc.h"
#include "engine/http_lite.h"
#include "engine/loudness.h"
#include "engine/null_output.h"
#include "engine/capture.h"
#include "engine/device_check.h"
#include "engine/self_test.h"
#include "engine/output_report.h"
#include "engine/system_audio.h"
#include "engine/airplay.h"
#include "engine/endpoint_output.h"
#include "engine/cast.h"
#include "engine/mdns.h"
#include "engine/net.h"
#include "engine/upnp.h"
#include "engine/upnp_output.h"
#include <QEvent>
#include <QMetaObject>

using namespace arietta;

namespace {

const QStringList kEqBandRoles = {"kind", "hz", "gain", "q", "hasGain"};
const QStringList kQueueRoles = {"entryId", "title", "artist", "album", "seconds", "current", "trackId"};    // trackId: the library's, 0 for none

QString text(const std::string& s) { return QString::fromUtf8(s.data(), (qsizetype)s.size()); }

// The same track of the same file.
bool same_place(const TrackRef& a, const TrackRef& b) { return a.path == b.path && a.subtrack == b.subtrack && a.area == b.area; }

}  // namespace

namespace {

const QStringList kOutputRoles = {"kind", "outputId", "name", "detail", "chosen", "added", "away"};      // added: a network player the listener named by its address; away: a player that did not answer when all were asked

// What a player on the network has shown of itself, as it is kept with the output.
QJsonObject kept_of(const std::shared_ptr<PlayerMemory>& memory) {
	const PlayerLearnt learnt = memory ? memory->get() : PlayerLearnt();
	QJsonArray plays, no_dsd;
	for (const std::string& kind : learnt.plays) plays.append(QString::fromStdString(kind));
	for (const std::string& form : learnt.no_dsd) no_dsd.append(QString::fromStdString(form));
	if (!learnt.less() && learnt.way.empty() && plays.isEmpty() && learnt.next.empty() && !learnt.file) return {};
	return {{"way", QString::fromStdString(learnt.way)}, {"limit", learnt.limit}, {"plays", plays}, {"noDsd", no_dsd}, {"next", QString::fromStdString(learnt.next)}, {"file", learnt.file}, {"over", QString::fromStdString(learnt.over)}};
}

std::shared_ptr<PlayerMemory> memory_of(const QJsonObject& kept) {
	PlayerLearnt learnt;
	learnt.way = kept.value("way").toString().toStdString();
	learnt.limit = std::clamp(kept.value("limit").toInt(), 0, 2);
	learnt.file = kept.value("file").toBool();
	learnt.over = kept.value("over").toString().toStdString();
	if (const QString next = kept.value("next").toString(); next == QLatin1String("ahead") || next == QLatin1String("late") || next == QLatin1String("no")) learnt.next = next.toStdString();
	for (const QJsonValue& kind : kept.value("plays").toArray()) learnt.plays.push_back(kind.toString().toStdString());
	// As it was kept before 2026-12-28: one step from one form to the next, and the WAV that said no length was "WAV".
	// (Beyond the second step a limit went along that nobody had looked for.)
	if (kept.contains("step")) {
		const int step = kept.value("step").toInt();
		learnt.limit = step == 1 || step == 2 ? step : 0;
		for (std::string& kind : learnt.plays) {
			if (kind.rfind("WAV with a length, ", 0) == 0) kind.replace(0, 19, "WAV, ");
			else if (kind.rfind("WAV, ", 0) == 0) kind.replace(0, 5, "WAV without a length, ");
		}
	}
	for (const QJsonValue& form : kept.value("noDsd").toArray()) learnt.no_dsd.push_back(form.toString().toStdString());
	auto memory = std::make_shared<PlayerMemory>();
	memory->set(std::move(learnt));
	return memory;
}

QString known_tracks(const QString& how) { return how == QLatin1String("joined") || how == QLatin1String("one") ? how : QStringLiteral("each"); }

int known_at_most(int khz) { return khz == 96 || khz == 48 ? khz : 0; }

// What a player on the network is sent at the most, as the listener has it: 96 kHz and 24 bits, or 48 kHz and 16;
// DSD as PCM then too.
void send_at_most(UpnpOutput::Options& to, int khz) {
	if (khz == 0) return;
	to.highest_rate = std::min(to.highest_rate, khz == 48 ? 48000u : 96000u);
	to.most_bits = khz == 48 ? 16 : 24;
	to.dsd_as = "off";
}

// The albums' pictures for a player on the network, which shows them: a JPEG of 480 points at most (DLNA's "small" one, which
// every player that shows any has to take). Both are asked on threads of the output's, never on the window's.
void with_pictures(UpnpOutput::Options& to, const std::shared_ptr<Playback::PicturesFrom>& from) {
	if (!from) return;
	to.picture = [from](const Output::Coming& c) -> std::string {
		if (c.path.empty() || c.live || is_stream_url(c.path)) return {};
		try {
			Library library(from->library);
			for (const TrackRow& track : library.file_tracks(c.path)) {
				AlbumRow album;
				if (track.album_id > 0 && library.album(track.album_id, album) && !album.cover.empty()) return std::to_string(album.id) + "?" + std::to_string(album.cover_mark);
			}
		} catch (const std::exception&) {       // (busy, or none yet: no picture)
		}
		return {};
	};
	to.picture_bytes = [from](const std::string& what) -> std::vector<uint8_t> {
		QString copies;
		{
			std::lock_guard lock(from->mutex);
			copies = from->copies;
		}
		const QImage whole(CoverProvider::copy_file(from->library, copies, std::strtoll(what.c_str(), nullptr, 10), 640));
		if (whole.isNull()) return {};
		const QImage small = whole.width() > 480 || whole.height() > 480 ? whole.scaled(480, 480, Qt::KeepAspectRatio, Qt::SmoothTransformation) : whole;
		QImage plain(small.size(), QImage::Format_RGB32);
		plain.fill(Qt::white);                   // (a JPEG has nothing to see through)
		QPainter(&plain).drawImage(0, 0, small);
		QByteArray bytes;
		QBuffer into(&bytes);
		if (!into.open(QIODevice::WriteOnly) || !plain.save(&into, "JPEG", 88)) return {};
		return {bytes.begin(), bytes.end()};
	};
}

std::unique_ptr<Output> make_output(const OutputChoice& choice, const QString& endpoint_keys, const std::shared_ptr<DefaultDevice>& default_device, const std::shared_ptr<Playback::PicturesFrom>& pictures) {
	if (choice.kind == "none") return std::make_unique<NullOutput>();
	if (choice.kind == "endpoint") {
		// An endpoint of Arietta's own, known by where it is ("192.168.1.30"); paired before
		// (pairEndpoint), or it says that it has not been.
		EndpointPlace place;
		if (!parse_endpoint_where(choice.id.toStdString(), place)) return std::make_unique<NullOutput>();
		EndpointOutput::Options to;
		to.host = place.host;
		to.port = place.port;
		to.keys_file = endpoint_keys.toStdString();
		return std::make_unique<EndpointOutput>(to);
	}
	if (choice.kind == "network") {
		// A player on the network, known by the address of its description; the rest it says itself when it is played to.
		UpnpOutput::Options to;
		to.player.description = choice.id.toStdString();
		to.player.name = choice.name.toStdString();
		// A player on this computer itself (another program; the tests' own) is waited for here alone.
		if (parse_url(to.player.description).host == "127.0.0.1") {
			to.only_here = true;
			to.port = 0;
		}
		send_at_most(to, choice.at_most);
		to.memory = choice.memory;
		to.tracks = choice.tracks.toStdString();
		with_pictures(to, pictures);
		return std::make_unique<UpnpOutput>(to);
	}
	if (choice.kind == "cast") {
		// A Google Cast device, known by where it is ("192.168.1.30:8009").
		CastDevice device;
		if (!parse_cast_where(choice.id.toStdString(), device)) return std::make_unique<NullOutput>();
		device.name = choice.name.toStdString();
		UpnpOutput::Options to = cast_output_options(device);
		if (device.address == "127.0.0.1") {
			to.only_here = true;
			to.port = 0;
		}
		send_at_most(to, choice.at_most);
		to.memory = choice.memory;
		to.tracks = choice.tracks.toStdString();
		with_pictures(to, pictures);
		return std::make_unique<UpnpOutput>(to);
	}
	if (choice.kind == "airplay") {
		// An AirPlay receiver, known by where it is ("192.168.1.30:7000").
		AirPlayOutput::Options to;
		if (!parse_airplay_where(choice.id.toStdString(), to.device)) return std::make_unique<NullOutput>();
		to.device.name = choice.name.toStdString();
		to.latency = (uint32_t)std::lround(std::clamp(choice.delay, 0.25, 4.0) * 44100);
		return std::make_unique<AirPlayOutput>(to);
	}
	// A device of this system's own.
	Route route = Route::Shared;
	const bool named = route_of(choice.kind.toStdString(), route);
	OutputOptions how;
	how.allow_dop = choice.dop;
	how.default_device = default_device;
	how.card_volume_for_dsd = choice.card_volume;
	std::string why;
	std::unique_ptr<Output> device = open_output(route, named ? choice.id.toStdString() : std::string(), how, &why);
	if (device) return device;
	std::fprintf(stderr, "arietta: %s\n", why.c_str());
	return std::make_unique<NullOutput>();
}

// Whether this Arietta knows such a way on this system. One it does not know (a state file made on
// another system, or by a later Arietta) is the default output here.
bool known_kind(const QString& kind, const QString& id) {
	static const QStringList ours = {"default", "none", "endpoint", "network", "cast", "airplay"};
	Route route = Route::Shared;
	return ours.contains(kind) || (route_of(kind.toStdString(), route) && !id.isEmpty());
}

// What is said where DSD over PCM was allowed for "the default output" without a device.
QString dop_words() {
	return Playback::tr("DSD over PCM (DoP) on the system's default output is now kept for one device. Switch it on again under Settings, Output, while the music plays on your DAC.");
}

// What a player on the network is, in the list of outputs.
QString network_words() {
	return Playback::tr("a player on the network: Arietta plays, and it fetches the sound from this computer");
}

QString cast_words() {
	return Playback::tr("Google Cast on the network: Arietta plays, and it fetches the sound from this computer");
}

QString airplay_words() {
	return Playback::tr("AirPlay on the network: Arietta plays, and sends it the sound at 44.1 kHz and 16 bits");
}

QString endpoint_words() {
	return Playback::tr("an endpoint of Arietta's own on the network: it plays through its own output, and says what becomes of the sound there");
}

// The words for a player kept or found, by its kind.
QString player_words(const QString& kind) {
	return kind == QLatin1String("cast") ? cast_words() : kind == QLatin1String("airplay") ? airplay_words() : kind == QLatin1String("endpoint") ? endpoint_words() : network_words();
}

bool is_player(const QString& kind) {
	return kind == QLatin1String("network") || kind == QLatin1String("cast") || kind == QLatin1String("airplay") || kind == QLatin1String("endpoint");
}

// The kind a kept player is of ("network" for those kept before there were others).
QString kept_kind(const QJsonValue& p) {
	const QString kind = p.toObject().value("kind").toString();
	return kind.isEmpty() ? QStringLiteral("network") : kind;
}

// What an output can do, in a line: "DSD64 to DSD256 as DSD · PCM to 384 kHz, 32 bits · stereo".
QString abilities(const DeviceCaps& o) {
	if (o.rates.empty() && o.dsd_rates.empty())
		return o.refused_all ? Playback::tr("refused every format it was asked for: its report says which")
		                     : Playback::tr("in use at the moment: what it can do is not known");
	QStringList parts;
	// One part of a sound card that the sound system offers in parts: which of its outputs.
	if (!o.part.empty()) parts.push_back(QString::fromStdString(o.part));
	std::vector<uint32_t> dsd;
	for (const uint32_t r : o.dsd_rates)
		if (r % 44100 == 0) dsd.push_back(r / 44100);
	if (dsd.size() == 1) parts.push_back(Playback::tr("DSD%1 as DSD").arg(dsd.front()));
	else if (!dsd.empty()) parts.push_back(Playback::tr("DSD%1 to DSD%2 as DSD").arg(dsd.front()).arg(dsd.back()));
	if (!o.rates.empty()) {
		const double top = o.rates.back() / 1000.0;
		parts.push_back(o.max_bits ? Playback::tr("PCM to %1 kHz, %2 bits").arg(QLocale().toString(top, 'g', 4)).arg(o.max_bits) : Playback::tr("PCM to %1 kHz").arg(QLocale().toString(top, 'g', 4)));
	}
	if (o.channels > 2 && o.part.empty()) parts.push_back(QStringLiteral("%1 channels").arg(o.channels));
	// A receiver that decodes coded streams itself is handed them as the files have them.
	QStringList streams;
	for (const StreamTaken& s : o.streams)
		if (o.takes_coding(s.coding)) streams.push_back(QString::fromLatin1(coding_name(s.coding)));
	if (!streams.isEmpty()) parts.push_back(Playback::tr("%1 as the file has it, for the receiver to decode").arg(streams.join(QLatin1Char(' ') + Playback::tr("and") + QLatin1Char(' '))));
	return parts.join(QStringLiteral(" · "));
}

}  // namespace

Playback::Playback(LibraryStore* library, const QString& state_file, const OutputChoice& output, QObject* parent)
	: QObject(parent), library_(library), queue_(kQueueRoles), output_(output), outputs_(kOutputRoles), state_file_(state_file), eq_bands_(kEqBandRoles) {
	// Another language: what is made of words here is asked for again (once, after the event that
	// comes for each translator put in or taken out).
	sound_ = new SoundPictures(tap_, this);
	if (library_) pictures_from_->library = library_->file();
	retranslate_.setSingleShot(true);
	retranslate_.setInterval(0);
	connect(&retranslate_, &QTimer::timeout, this, [this] { emit progressChanged(); });
	if (QCoreApplication::instance()) QCoreApplication::instance()->installEventFilter(this);
	// The output of last time, unless the command line named one.
	bool dop_to_say = false;
	if (!state_file_.isEmpty()) {
		QFile file(state_file_);
		if (file.open(QIODevice::ReadOnly)) {
			const QJsonObject kept = QJsonDocument::fromJson(file.readAll()).object().value("output").toObject();
			if (output_.given) {
				kept_output_ = kept;           // named for this run alone: the one chosen in the app stays the choice
			} else if (kept.contains("kind")) {
				output_.kind = kept.value("kind").toString(QStringLiteral("default"));
				output_.id = kept.value("id").toString();
				output_.name = kept.value("name").toString();
				// As the default output from here on, or a word about one DAC (DSD over PCM) would hold for whatever that is.
				if (!known_kind(output_.kind, output_.id)) output_.kind = QStringLiteral("default"), output_.id.clear(), output_.name.clear();
				dop_to_say = !takeDop(output_, kept);
				output_.card_volume = kept.value("cardVolume").toBool();
				output_.delay = kept.value("delay").toDouble(0.5);
				output_.at_most = known_at_most(kept.value("sentAtMost").toInt());
				output_.tracks = known_tracks(kept.value("tracksSent").toString());
				output_.memory = memory_of(kept.value("player").toObject());
				// An output that was kept under a number the system deals out anew at every start
				// (an HDMI output: a receiver yesterday, a monitor today) is what was connected to it.
				Route route = Route::Shared;
				if (route_of(output_.kind.toStdString(), route)) {
					kept_output_id_ = output_.id;
					output_.id = text(output_id_now(route, output_.id.toStdString(), output_.name.toStdString()));
				}
			}
		}
	}
	cover_pool_.setMaxThreadCount(1);
	lyrics_pool_.setMaxThreadCount(1);
	queue_pool_.setMaxThreadCount(1);              // one writer: an older queue never lands after a newer one
	message_timer_.setSingleShot(true);
	connect(&message_timer_, &QTimer::timeout, this, [this] { say({}); });
	// Files opened together (openTogether): handed on once nothing more has come for a while.
	together_timer_.setSingleShot(true);
	connect(&together_timer_, &QTimer::timeout, this, [this] {
		QCollator order;
		order.setNumericMode(true);
		order.setCaseSensitivity(Qt::CaseInsensitive);
		QMap<int, QStringList> all;
		all.swap(together_);
		for (auto it = all.cbegin(); it != all.cend(); ++it) {
			QStringList files = it.value();
			files.removeDuplicates();
			std::stable_sort(files.begin(), files.end(), [&order](const QString& a, const QString& b) { return order.compare(a, b) < 0; });
			read(files, it.key(), 0);
		}
	});
	lyric_timer_.setSingleShot(true);
	lyric_timer_.setTimerType(Qt::PreciseTimer);
	connect(&lyric_timer_, &QTimer::timeout, this, &Playback::followLyrics);
	since_position_.start();
	eq_dir_ = QFileInfo(text(library_->file())).absolutePath() + QStringLiteral("/equalisers");
	lyrics_dir_ = QFileInfo(text(library_->file())).absolutePath() + QStringLiteral("/lyrics");
	correction_dir_ = QFileInfo(text(library_->file())).absolutePath() + QStringLiteral("/corrections");
	endpoint_keys_ = QFileInfo(text(library_->file())).absolutePath() + QStringLiteral("/endpoints");
	// A library folder found again elsewhere: what is queued from it follows it there.
	// The album being heard has got a picture, or another one.
	connect(library_, &LibraryStore::contentChanged, this, [this] {
		if (!album_id_) return;
		const QString now = library_->coverOfAlbum(album_id_);
		if (now == cover_) return;
		showCoverOfAlbum(now);
		emit trackChanged();
		emit coverFileChanged();
	});
	connect(library_, &LibraryStore::relocated, this, [this](const QString& from, const QString& to, const std::vector<TrackRef>& relative) {
		const std::string before = from.toStdString(), after = to.toStdString();
		relocateLyrics(before, after, relative);
		if (session_) session_->relocate(before, after);
	});
	makeSession();
	// A manual measurement can outlive ReplayGain. Remember starts, stops and completion,
	// without writing state on every progress tick.
	connect(library_, &LibraryStore::measureChanged, this, [this, last = false]() mutable {
		const bool running = library_->measuring() && !library_->measurementStopped();
		if (running != last) state_dirty_ = true;
		last = running;
	});
	restoreState();
	if (dop_to_say) {
		state_dirty_ = true;
		note(dop_words());
	}
	// What a preset would change is said again where the settings or what is kept changed.
	for (auto changed : {&Playback::progressChanged, &Playback::eqChanged, &Playback::correctionChanged}) connect(this, changed, this, &Playback::refreshPresets);
	// Written now and then while things change, so that a crash or a power cut loses little.
	auto* keeper = new QTimer(this);
	keeper->setInterval(20000);
	connect(keeper, &QTimer::timeout, this, [this] {
		if (state_dirty_ || state_.playing) saveState();
	});
	keeper->start();
}

void Playback::makeSession(bool silent) {
	// These setters skip unchanged values. Compare with the new session's defaults,
	// even when reopening the same output with the same processing settings.
	mix_levels_ = {};
	dsd_to_pcm_ = {};
	// What interrupts the sound is counted from the first time this Arietta used the output.
	if (!counted_since_.contains(outputKey(output_))) counted_since_.insert(outputKey(output_), QDateTime::currentMSecsSinceEpoch());
	SessionEvents on;
	// The session speaks from its own threads; the window's thread looks at its state when told.
	on.on_queue = [this] { wake(); };
	on.on_track = [this] { wake(); };
	on.on_progress = [this] { wake(); };
	on.on_error = [this](const std::string& what) {
		QMetaObject::invokeMethod(this, [this, what] {
			say(EngineWords::of(what));
			// One that has lost this Arietta's key says so when it is played to: its figures are asked for then.
			if (output_.kind == QLatin1String("endpoint")) lookAtEndpoint(output_.id, output_.name);
		}, Qt::QueuedConnection);
	};
	on.on_notice = [this](const std::string& what) { QMetaObject::invokeMethod(this, [this, what] { note(EngineWords::of(what)); }, Qt::QueuedConnection); };
	on.on_interruption = [this](const Interruption& what) { QMetaObject::invokeMethod(this, [this, what] { interrupted(what); }, Qt::QueuedConnection); };
	on.on_heard = [this](int64_t track, bool heard) { QMetaObject::invokeMethod(this, [this, track, heard] { library_->countHeard(track, heard); }, Qt::QueuedConnection); };
	// Into the record of what was listened to, unless the listener wants none kept.
	on.on_listened = [this](const Listened& what) {
		QMetaObject::invokeMethod(this, [this, what] {
			for (const auto& [who, tell] : also_listened_) tell(what);
			// Where a long track was left, for it to go on from there (start()).
			if (setting(QStringLiteral("goOn"), true).toBool()) library_->noteLeft(what);
			if (!setting(QStringLiteral("history"), true).toBool()) return;
			// A station's hours go into its own count, not into the record of music (where one
			// evening of radio would outweigh every album).
			if (is_stream_url(what.path)) {
				if (what.seconds >= 5) library_->stationHeard(what.path);
				return;
			}
			library_->noteListened(what);
		}, Qt::QueuedConnection);
	};
	// Once Arietta ends (endSession) nothing sounds any more, whatever is still asked for, and nobody is told.
	if (closing_) on = {};
	OutputChoice none = output_;
	none.kind = QStringLiteral("none");
	default_device_ = std::make_shared<DefaultDevice>(DefaultDevice::Device{output_.dop_for.toStdString(), output_.dop_name.toStdString()});
	session_ = std::make_unique<Session>(std::make_unique<arietta::TapOutput>(make_output(silent || closing_ ? none : output_, endpoint_keys_, default_device_, pictures_from_), tap_), std::move(on));
}

// "--dop" with no output named is a word about the first device the music is led to. The output
// says which that was, and it is kept from then on.
void Playback::noteDopDevice() {
	if (!output_.dop || output_.kind != QLatin1String("default") || !output_.dop_for.isEmpty() || !default_device_) return;
	const DefaultDevice::Device first = default_device_->dop_for();
	if (first.id.empty()) return;
	output_.dop_for = text(first.id);
	output_.dop_name = text(first.name);
	state_dirty_ = true;
	if (!closing_) emit outputChanged();
}

// The session is tied to its output, so another output means another session: the queue, the
// place in it and the settings are carried over, and what was playing goes on.
QJsonObject Playback::settingsOfOutput() const {
	return {{"equaliser", eq_name_}, {"correction", correction_name_}, {"crossfeed", crossfeed()}, {"toDsd", to_dsd_}, {"modulator", modulator_}, {"dsdStays", dsd_stays_}, {"upsampling", upsampling_},
	        {"upsampleTo", upsample_to_}, {"filter", filter()},
	        {"streams", streams_}, {"dop", output_.dop}, {"dopFor", output_.dop_for}, {"dopName", output_.dop_name}, {"cardVolume", output_.card_volume}, {"delay", output_.delay}, {"sentAtMost", output_.at_most}, {"tracksSent", output_.tracks}, {"player", kept_of(output_.memory)},
	        {"mono", mono()}, {"mix", QJsonObject{{"centre", mix_levels_.centre_db}, {"surrounds", mix_levels_.surround_db}, {"lfe", mix_levels_.lfe}}},
	        {"dsdFilter", QString::fromLatin1(dsd_filter_name(dsd_to_pcm_.filter))}, {"dsdUp", dsdUp()}, {"preset", preset_taken_}};
}

void Playback::takeSettingsOfOutput(const QJsonObject& settings) {
	chooseEq(settings.value("equaliser").toString());
	chooseCorrection(settings.value("correction").toString());
	setMono(settings.value("mono").toBool());
	setCrossfeed(settings.value("crossfeed").toInt());
	const QJsonObject mix = settings.value("mix").toObject();
	setMixLevels(mix.value("centre").toDouble(-3), mix.value("surrounds").toDouble(-3), mix.value("lfe").toBool());
	DsdFilter dsd_filter = DsdFilter::Standard;
	dsd_filter_from(settings.value("dsdFilter").toString().toStdString(), dsd_filter);
	setDsdToPcm((int)dsd_filter, settings.value("dsdUp").toBool());
	setFilter(settings.value("filter").toInt());
	setUpsampleTo(settings.value("upsampleTo").toString(QStringLiteral("highest")));
	setUpsampling(settings.value("upsampling").toBool());
	modulator_ = settings.value("modulator").toInt();
	setToDsd(settings.value("toDsd").toInt());
	setDsdStays(settings.value("dsdStays").toBool());
	setStreams(settings.value("streams").toBool(true));
	preset_taken_ = settings.value("preset").toString();
	refreshPresets();
	// DSD over PCM is a word about the output's DAC: it is part of the choice the session was made with (make_output).
}

void Playback::setStreams(bool on) {
	streams_ = on;
	session_->set_streams(on);
	state_dirty_ = true;
	emit progressChanged();
}

QString Playback::streamsNow() const {
	if (!state_.playing) return {};
	const AudioFormat& f = state_.now.source_format;
	if (f.kind != SampleKind::Coded) return {};
	return f.objects ? tr("What plays now is a %1 stream with %2, handed to the receiver as the file has it.").arg(QString::fromLatin1(coding_name(f.coding)), QString::fromLatin1(objects_name(f.coding)))
	                 : tr("What plays now is a %1 stream, handed to the receiver as the file has it.").arg(QString::fromLatin1(coding_name(f.coding)));
}

void Playback::setUpsampling(bool on) {
	upsampling_ = on;
	session_->set_upsampling(on);
	state_dirty_ = true;
	emit progressChanged();
}

void Playback::setUpsampleTo(const QString& words) {
	UpsampleTo to;
	if (!parse_upsample_to(words.toStdString(), to)) to = UpsampleTo{};
	upsample_to_ = QString::fromStdString(upsample_to_text(to));
	session_->set_upsample_to(to);
	state_dirty_ = true;
	emit progressChanged();
}

void Playback::setModulator(int order) {
	modulator_ = order == 7 || order == 5 ? order : 0;
	setToDsd(to_dsd_);
}

void Playback::setFilter(int filter) {
	filter_ = filter >= 0 && filter <= (int)ResampleFilter::Apodizing ? (ResampleFilter)filter : ResampleFilter::Sharp;
	session_->set_resample_filter(filter_);
	state_dirty_ = true;
	emit progressChanged();
}

void Playback::changeOutput(const OutputChoice& to) {
	const SessionState before = session_->state();
	noteDopDevice();
	// What was set stays with the output that is left; the one that comes has its own (a new one: nothing).
	per_output_[outputKey(output_)] = settingsOfOutput();
	const Hearing heard = session_->close();
	session_.reset();
	QCoreApplication::sendPostedEvents(this, QEvent::MetaCall);
	output_ = to;
	recordEvent(QStringLiteral("Output selected · ") + output_.kind);
	makeSession();
	takeSettingsOfOutput(per_output_.value(outputKey(output_)).toObject());
	session_->take_over(before, heard);
	state_dirty_ = true;
	emit outputChanged();
	for (int i = 0; i < outputs_.count(); ++i)
		outputs_.set(i, "chosen", outputs_.value(i, "kind").toString() == output_.kind && outputs_.value(i, "outputId").toString() == output_.id);
	wake();
	saveState();
}

void Playback::chooseOutput(const QString& kind, const QString& id) {
	if (kind == output_.kind && id == output_.id) {
		if (output_.given) state_dirty_ = true;
		output_.given = false;             // chosen now, though it was named for this run alone
		return;
	}
	if (checking_) {
		say(tr("The output in use is being checked: choose another when the check is done."));
		return;
	}
	OutputChoice to = output_;
	to.given = false;
	to.kind = kind;
	to.id = id;
	to.name.clear();
	// Whether its DAC understands DSD over PCM is said of each output by itself.
	const bool dop_known = takeDop(to, per_output_.value(outputKey(to)).toObject());
	to.card_volume = per_output_.value(outputKey(to)).toObject().value("cardVolume").toBool();
	to.delay = per_output_.value(outputKey(to)).toObject().value("delay").toDouble(0.5);
	to.at_most = known_at_most(per_output_.value(outputKey(to)).toObject().value("sentAtMost").toInt());
	to.tracks = known_tracks(per_output_.value(outputKey(to)).toObject().value("tracksSent").toString());
	to.memory = memory_of(per_output_.value(outputKey(to)).toObject().value("player").toObject());
	for (int i = 0; i < outputs_.count(); ++i)
		if (outputs_.value(i, "kind").toString() == kind && outputs_.value(i, "outputId").toString() == id) to.name = outputs_.value(i, "name").toString();
	changeOutput(to);
	if (!dop_known) note(dop_words());
	if (kind == QLatin1String("endpoint")) lookAtEndpoint(id, to.name);
}

// Whether the output's DAC understands DSD over PCM, as it was kept. "The default output" may be
// another device by now, so there the word holds for the one it was said of. Settings from before
// 0.6.4 name none: DSD over PCM is off then until it is allowed for one, and false says so.
bool Playback::takeDop(OutputChoice& to, const QJsonObject& kept) const {
	const bool by_default = to.kind == QLatin1String("default");
	to.dop = kept.value("dop").toBool();
	to.dop_for = by_default ? kept.value("dopFor").toString() : QString();
	to.dop_name = by_default ? kept.value("dopName").toString() : QString();
	if (!by_default || !to.dop || !to.dop_for.isEmpty()) return true;
	to.dop = false;
	return false;
}

// Whether an endpoint chosen has this Arietta's key: one connection, its challenge read and
// nothing sent (the endpoint lets such a look go without a word). Not paired, its figures are
// asked for where the endpoint was added (`toPair`), not left to the first song's failure.
void Playback::lookAtEndpoint(const QString& id, const QString& name) {
	newest_endpoint_look_ = beginLook({}, [this, id, name, keys = endpoint_keys_.toStdString()] {
		EndpointPlace place;
		std::string why;
		const bool there = endpoint_at(id.toStdString(), keys, place, &why);
		return [this, id, name, there, place](quint64 number) {
			if (!there || number != newest_endpoint_look_) return;
			if (!place.paired) {
				to_pair_ = QVariantMap{{"id", id}, {"name", place.name.empty() ? name : text(place.name)}};
				emit pairingChanged();
			} else if (to_pair_.value("id").toString() == id) {
				to_pair_.clear();
				emit pairingChanged();
			}
		};
	});
}

quint64 Playback::beginLook(const QString& where, std::function<std::function<void(quint64)>()> look) {
	// Those that have answered are over but for the end of their threads.
	for (auto it = looks_.begin(); it != looks_.end();) {
		if (!(*it)->answered) {
			++it;
			continue;
		}
		(*it)->thread.join();
		it = looks_.erase(it);
	}
	Look* mine = looks_.emplace_back(std::make_unique<Look>()).get();
	mine->number = ++looks_begun_;
	mine->where = where;
	mine->give_up = closing_;
	mine->thread = std::thread([this, mine, look = std::move(look)] {
		const net::GiveUp until_asked(mine->give_up);
		QMetaObject::invokeMethod(this, [this, mine, then = look()] {
			mine->answered = true;
			if (!closing_) then(mine->number);
		}, Qt::QueuedConnection);
	});
	return mine->number;
}

void Playback::giveUpLooks() {
	for (const std::unique_ptr<Look>& l : looks_) l->give_up = true;
	give_up_listing_ = true;
}

void Playback::addPlayer(const QString& typed) {
	const QString address = typed.trimmed();
	if (address.isEmpty()) return;
	note(tr("Looking for a player at %1").arg(address));
	// Looked for already: that one's answer is the one waited for.
	for (const std::unique_ptr<Look>& l : looks_)
		if (!l->answered && l->where == address) {
			newest_add_ = l->number;
			return;
		}
	newest_add_ = beginLook(address, [this, where = address.toStdString(), keys = endpoint_keys_.toStdString()] {
		// An endpoint of Arietta's own first (one connection at its port), then a UPnP player (it
		// says the most of itself), then a Google Cast device, then an AirPlay receiver.
		UpnpPlayer player;
		std::string why;
		QString kind = QStringLiteral("network");
		EndpointPlace endpoint;
		std::string not_endpoint;
		bool found = endpoint_at(where, keys, endpoint, &not_endpoint, 1500);
		if (found) {
			kind = QStringLiteral("endpoint");
			player.name = endpoint.name;
			player.description = endpoint.where();
		}
		// (One of another release is what is there, and nothing else is looked for.)
		if (endpoint.other_release) why = not_endpoint;
		else if (!found) found = upnp_at(where, player, &why);
		if (!found && !endpoint.other_release) {
			CastDevice device;
			std::string not_cast;
			if (cast_at(where, device, &not_cast)) {
				found = true;
				kind = QStringLiteral("cast");
				player = cast_player(device);
				player.description = device.where();
			}
		}
		if (!found && !endpoint.other_release) {
			AirPlayDevice device;
			std::string not_airplay;
			if (airplay_at(where, device, &not_airplay)) {
				found = true;
				kind = QStringLiteral("airplay");
				player.name = device.name;
				player.description = device.where();
			}
		}
		return [this, found, player, why, where, kind, endpoint](quint64 number) {
			if (!found) {
				// Another address was typed since (this one was mistyped, most likely): that one's answer counts.
				if (number != newest_add_) return;
				say(tr("No player was found at %1: %2").arg(text(where), EngineWords::of(why)));
				return;
			}
			const QString description = text(player.description);
			QJsonArray kept;
			bool had = false;   // added by its address before (perhaps by another address of the same device)
			for (const QJsonValue& p : players_) {
				if (p.toObject().value("description").toString() != description) kept.push_back(p);
				else had = true;
			}
			bool answered = false;   // in the list since it answered when players were looked for
			for (int i = 0; i < outputs_.count(); ++i)
				answered |= outputs_.value(i, "kind").toString() == kind && outputs_.value(i, "outputId").toString() == description;
			QJsonObject one{{"name", text(player.name)}, {"description", description}};
			if (kind != QLatin1String("network")) one.insert("kind", kind);
			kept.push_back(one);
			players_ = kept;
			state_dirty_ = true;
			saveState();
			if (kind == QLatin1String("endpoint") && !endpoint.paired) {
				note(tr("Found: %1, an endpoint of Arietta's own. Type the six figures it shows under the address to pair with it.").arg(text(player.name)));
				to_pair_ = QVariantMap{{"id", description}, {"name", text(player.name)}};
				emit pairingChanged();
			} else if (had) note(tr("%1 is in the list of outputs already.").arg(text(player.name)));
			else if (answered) note(tr("%1 was in the list of outputs already, since it answered when players were looked for. Now it stays there also when it does not answer.").arg(text(player.name)));
			else note(tr("Found: %1. It is in the list of outputs now.").arg(text(player.name)));
			listOutputs();
		};
	});
}

void Playback::pairEndpoint(const QString& figures) {
	// The endpoint that waits for its figures, else the one in use.
	const QString id = !to_pair_.value("id").toString().isEmpty() ? to_pair_.value("id").toString()
	                 : output_.kind == QLatin1String("endpoint") ? output_.id : QString();
	if (id.isEmpty() || pairing_) return;
	if (pairer_.joinable()) pairer_.join();
	EndpointPlace place;
	if (!parse_endpoint_where(id.toStdString(), place)) return;
	pairing_ = true;
	emit pairingChanged();
	EndpointOutput::Options to;
	to.host = place.host;
	to.port = place.port;
	to.keys_file = endpoint_keys_.toStdString();
	// What the endpoint shows of this Arietta, so that its keeper can tell one Arietta from another.
	to.name = (QStringLiteral("Arietta on ") + QSysInfo::machineHostName()).toStdString();
	to.figures = figures.trimmed().toStdString();
	const std::string where = id.toStdString();
	pairer_ = std::thread([this, to, where, id] {
		// Paired already: nothing more (a second connection from here would take the endpoint
		// over from the session's own).
		EndpointPlace now;
		std::string why;
		bool ok = endpoint_at(where, to.keys_file, now, &why);
		bool before = ok && now.paired;
		std::string name = now.name;
		if (ok && !before) {
			EndpointOutput out(to);
			ok = out.reach(&why);
			name = out.endpoint_name();
		}
		QMetaObject::invokeMethod(this, [this, ok, before, why, name, id] {
			if (closing_) return;
			pairing_ = false;
			if (ok && to_pair_.value("id").toString() == id) to_pair_.clear();
			emit pairingChanged();
			const bool in_use = output_.kind == QLatin1String("endpoint") && output_.id == id;
			if (!ok) say(tr("Not paired: %1").arg(EngineWords::of(why)));
			else if (before) note(tr("This Arietta is paired with %1 already.").arg(text(name)));
			else if (in_use) note(tr("Paired with %1: Arietta plays to it from now on.").arg(text(name)));
			else note(tr("Paired with %1. Choose it in the list of outputs to play there.").arg(text(name)));
		}, Qt::QueuedConnection);
	});
}

void Playback::forgetPlayer(const QString& description) {
	if (to_pair_.value("id").toString() == description) {
		to_pair_.clear();
		emit pairingChanged();
	}
	QJsonArray kept;
	for (const QJsonValue& p : players_)
		if (p.toObject().value("description").toString() != description) kept.push_back(p);
	players_ = kept;
	state_dirty_ = true;
	saveState();
	listOutputs();
}

// While the output is checked, the session is on no output and the device is the check's: nothing
// may play (it would play into nothing, be counted as heard and go on on the device afterwards)
// and nothing may make the session anew on the device (`changing`: a setting of the output).
bool Playback::busyChecking(bool changing) {
	if (!checking_) return false;
	say(changing ? tr("The output is being checked: change this when the check is done.") : tr("The output is being checked: play when the check is done."));
	return true;
}

void Playback::setDop(bool dop) {
	const bool by_default = output_.kind == QLatin1String("default");
	if ((dop == output_.dop && !(dop && by_default)) || busyChecking(true)) return;
	OutputChoice to = output_;
	to.dop = dop;
	to.dop_for.clear();
	to.dop_name.clear();
	if (dop && by_default) {
		// The device the music goes to. The system's default is another where the listener has moved
		// Arietta to this one in the desktop's mixer: it counts only while no stream says better.
		DefaultDevice::Device now = default_device_->now();
		if (now.id.empty()) {
			const DeviceCaps system = default_output_now();
			now = {system.id, system.name};
		}
		if (now.id.empty()) {
			say(tr("Which device is the system's default output cannot be told now, so DSD over PCM cannot be switched on for it."));
			return;
		}
		to.dop_for = text(now.id);
		to.dop_name = text(now.name);
		if (output_.dop && to.dop_for == output_.dop_for) return;
	}
	changeOutput(to);
}

void Playback::setCardVolume(bool on) {
	if (on == output_.card_volume || busyChecking(true)) return;
	OutputChoice to = output_;
	to.card_volume = on;
	changeOutput(to);
}

void Playback::setAirplayDelay(double seconds) {
	seconds = std::clamp(seconds, 0.25, 4.0);
	if (seconds == output_.delay || busyChecking(true)) return;
	OutputChoice to = output_;
	to.delay = seconds;
	changeOutput(to);
}

void Playback::setSentAtMost(int khz) {
	khz = known_at_most(khz);
	if ((khz == output_.at_most && sentLess().isEmpty()) || busyChecking(true)) return;
	OutputChoice to = output_;
	to.at_most = khz;
	to.memory = std::make_shared<PlayerMemory>();
	changeOutput(to);
	emit sentLessChanged();
}

// Chosen anew, the same again too, what the player was found to do with the next track is forgotten: it is tried again.
void Playback::setTracksSent(const QString& how) {
	const QString one = known_tracks(how);
	if (busyChecking(true)) return;
	PlayerLearnt learnt = output_.memory ? output_.memory->get() : PlayerLearnt();
	if (one == output_.tracks && learnt.next.empty()) return;
	learnt.next.clear();
	OutputChoice to = output_;
	to.tracks = one;
	to.memory = std::make_shared<PlayerMemory>();
	to.memory->set(std::move(learnt));
	changeOutput(to);
}

QString Playback::sentLess() const {
	const PlayerLearnt learnt = output_.memory ? output_.memory->get() : PlayerLearnt();
	if (learnt.limit == 1 && learnt.way != "bare") return tr("At an earlier try this player did not play more than 96 kHz, so it is sent no more. Choose again to try anew.");
	if (learnt.limit > 1 || learnt.way == "bare") return tr("At an earlier try this player did not play more than 48 kHz and 16 bits, so it is sent no more. Choose again to try anew.");
	if (!learnt.no_dsd.empty()) return tr("At an earlier try this player did not play the DSD it says it takes, so it is sent PCM. Choose again to try anew.");
	return {};
}

void Playback::listOutputs() {
	if (listing_ || closing_) return;
	// An endpoint in use that has lost this Arietta's key (its keys file made anew) asks for its
	// figures here too.
	if (look_for_players_ && output_.kind == QLatin1String("endpoint")) lookAtEndpoint(output_.id, output_.name);
	if (lister_.joinable()) lister_.join();
	listing_ = true;
	emit outputsListed();
	// Asking the sound system takes a moment: not in the window's thread.
	lister_ = std::thread([this] {
		QVector<QVariantList> rows;
		std::string why;
		const std::vector<DeviceCaps> shared = list_outputs(Route::Shared, &why);
		QString default_name;
		for (const DeviceCaps& o : shared)
			if (o.is_default) default_name = text(o.name);
		rows.push_back({"default", "", tr("The system's default output"), default_name.isEmpty() ? EngineWords::of(why) : tr("now: %1").arg(default_name), false, false});
		for (const DeviceCaps& o : shared) {
			// Without PipeWire the shared way is ALSA's default device alone: the row above is it.
			if (o.id == "default") continue;
			rows.push_back({QString::fromStdString(route_kind(Route::Shared)), text(o.id), text(o.name), o.hardware ? abilities(o) : tr("not a sound device: a filter or virtual output"), false, false});
		}
		for (const DeviceCaps& o : list_outputs(Route::Direct))
			rows.push_back({QString::fromStdString(route_kind(Route::Direct)), text(o.id), text(o.name), tr("directly and exclusively, past the sound system · ") + abilities(o), false, false});
		// ASIO® drivers (Windows) by their names: one is loaded only when it plays, since loading
		// it may take its device from another program. What one said it takes when it was asked
		// (it played) is shown with it from then on, DSD too.
		for (const DeviceCaps& o : list_outputs(Route::Asio)) {
			QString words = o.hardware ? tr("through its ASIO® driver, to the device alone") : tr("an ASIO® driver that hands the sound on to the system");
			words += QStringLiteral(" · ") + (o.rates.empty() && o.dsd_rates.empty() ? tr("what it takes is asked the first time it plays") : abilities(o));
			rows.push_back({QString::fromStdString(route_kind(Route::Asio)), text(o.id), text(o.name), words, false, false});
		}
		// The sound devices of this computer are shown at once; the players on the network when
		// those that answer have answered (asking around takes two or three seconds).
		const auto show = [this](const QVector<QVariantList>& rows, bool done) {
			QMetaObject::invokeMethod(this, [this, rows, done] { showOutputs(rows, done, look_for_players_); }, Qt::QueuedConnection);
		};
		show(rows, !look_for_players_);
		if (!look_for_players_) return;
		const net::GiveUp until_asked(give_up_listing_);
		// UPnP's question and multicast DNS's at once (the answers to the second come to its own
		// port, which firewalls commonly let in): one question for Google Cast and AirPlay.
		std::vector<MdnsService> named;
		std::thread mdns_look([this, &named] {
			const net::GiveUp until_asked(give_up_listing_);
			named = mdns_find({"_googlecast._tcp", "_raop._tcp"}, 2500);
		});
		std::vector<UpnpPlayer> players = upnp_find(2500, UpnpOutput::kPort);
		mdns_look.join();
		// An AirPlay receiver is often a network player too (AV receivers, HEOS), and is asked directly.
		std::vector<std::string> receivers;
		for (const MdnsService& s : named)
			if (s.kind == "_raop._tcp") receivers.push_back(s.address);
		upnp_ask_also(players, receivers);
		for (const UpnpPlayer& player : players)
			rows.push_back({"network", text(player.description), text(player.name), network_words() + (player.model.empty() ? QString() : QStringLiteral(" · ") + text(player.model)), false, false});
		for (const MdnsService& s : named) {
			if (s.kind == "_googlecast._tcp") {
				const CastDevice device = cast_device_of(s);
				rows.push_back({"cast", text(device.where()), text(device.name), cast_words() + (device.model.empty() ? QString() : QStringLiteral(" · ") + text(device.model)), false, false});
			} else {
				// Only one that takes what Arietta sends (not AirPlay 2's encrypted streams alone).
				const AirPlayDevice device = airplay_device_of(s);
				if (!device.takes_plain()) continue;
				rows.push_back({"airplay", text(device.where()), text(device.name), airplay_words() + (device.model.empty() ? QString() : QStringLiteral(" · ") + text(device.model)), false, false});
			}
		}
		show(rows, true);
	});
}

void Playback::showOutputs(const QVector<QVariantList>& rows, bool done, bool all_asked) {
	QVector<QVariantList> marked = rows;
	// The players the listener added by address, and the one in use, are there whether they answered or not.
	const auto listed = [&](const QString& kind, const QString& description) {
		return std::any_of(marked.begin(), marked.end(), [&](const QVariantList& row) { return row[0].toString() == kind && row[1].toString() == description; });
	};
	for (const QJsonValue& p : players_)
		if (!listed(kept_kind(p), p.toObject().value("description").toString()))
			marked.push_back({kept_kind(p), p.toObject().value("description").toString(), p.toObject().value("name").toString(), player_words(kept_kind(p)) + QStringLiteral(" · ") + tr("added by its address"), false, true});
	if (is_player(output_.kind) && !listed(output_.kind, output_.id)) marked.push_back({output_.kind, output_.id, output_.name, player_words(output_.kind), false, false});
	// Until the network has answered, the players of the look before stay, and those that answer
	// keep their places, new ones after them: a list being read does not move under the pointer.
	const QVector<QVariantList> before = outputs_.snapshot();
	if (!done)
		for (const QVariantList& row : before)
			if (is_player(row[0].toString()) && !listed(row[0].toString(), row[1].toString())) marked.push_back(row);
	const auto place = [&](const QVariantList& row) {
		if (!is_player(row[0].toString())) return qsizetype(-1);
		const auto was = std::find_if(before.begin(), before.end(), [&](const QVariantList& old) { return old[0] == row[0] && old[1] == row[1]; });
		return was - before.begin();
	};
	std::stable_sort(marked.begin(), marked.end(), [&](const QVariantList& a, const QVariantList& b) { return place(a) < place(b); });
	for (QVariantList& row : marked) {
		row[4] = row[0].toString() == output_.kind && row[1].toString() == output_.id;
		// Those that were asked with all the others and did not answer are said to be so: one kept from the last time may be
		// switched off. (Not the one that plays, whatever it answers; an endpoint is not asked with them.)
		const QString kind = row[0].toString();
		const bool asked = kind == QLatin1String("network") || kind == QLatin1String("cast") || kind == QLatin1String("airplay");
		const auto in = [&](const QVector<QVariantList>& list) { return std::find_if(list.begin(), list.end(), [&](const QVariantList& one) { return one[0] == row[0] && one[1] == row[1]; }); };
		bool away = all_asked && asked && !(row[4].toBool() && state_.playing && !state_.paused) && in(rows) == rows.end();
		if (away && !done) {                             // (what the look before found, until this one is over)
			const auto was = in(before);
			away = was != before.end() && was->value(6).toBool();
		}
		row.resize(6);
		row.push_back(away);
		// One that answered and was also named by the listener can be taken out of what is kept all the same.
		if (is_player(row[0].toString()))
			for (const QJsonValue& p : players_) row[5] = row[5].toBool() || (kept_kind(p) == row[0].toString() && p.toObject().value("description").toString() == row[1].toString());
	}
	outputs_.reset(std::move(marked));
	listing_ = !done;
	emit outputsListed();
}

void Playback::makeReport() {
	if (reporting_) return;
	if (reporter_.joinable()) reporter_.join();
	reporting_ = true;
	emit reportChanged();
	// What the app knows is taken here, in the window's thread; what the system says, in the
	// thread, since asking the sound system and the driver takes a moment.
	QString app = QStringLiteral("In the app (Qt %1):\n").arg(QString::fromLatin1(qVersion()));
	app += QStringLiteral("  Output chosen: %1%2%3\n").arg(output_.kind, output_.id.isEmpty() ? QString() : QStringLiteral(" ") + output_.id,
	                                                         !output_.dop ? QString() : dopFor().isEmpty() ? QStringLiteral(" (said to understand DSD over PCM)")
	                                                                       : QStringLiteral(" (DSD over PCM allowed for %1 alone)").arg(dopFor()));
	if (state_.playing || !state_.now.output_path.empty()) {
		app += QStringLiteral("  %1: %2 · %3\n").arg(state_.paused ? QStringLiteral("Paused") : QStringLiteral("Playing"), text(state_.now.codec), text(state_.now.source_format.describe()));
		app += QStringLiteral("  The way to the device: %1\n").arg(text(state_.now.output_path));
	} else {
		app += QStringLiteral("  Nothing is playing.\n");
	}
	app += interruptionsText();
	if (!events_.isEmpty()) app += QStringLiteral("\nPlayback events across outputs (this session)\n") + events_.join(QLatin1Char('\n')) + QLatin1Char('\n');
	Route route = Route::Shared;
	const bool system = output_.kind == "default" || route_of(output_.kind.toStdString(), route);
	const std::string id = output_.kind == "default" ? std::string() : output_.id.toStdString();
	const std::string kind = output_.kind.toStdString();
	reporter_ = std::thread([this, app, route, system, id, kind] {
		std::string text = system ? output_report(route, id)
		                 : report_head() + "\n" +
		                       (kind == "network" ? "A player on the network (" + id + "): what it does with the sound cannot be seen from here.\n"
		                        : kind == "cast"  ? "A Google Cast device on the network (" + id + "): what it does with the sound cannot be seen from here.\n"
		                        : kind == "airplay" ? "An AirPlay receiver on the network (" + id + "): what it does with the sound cannot be seen from here.\n"
		                        : kind == "endpoint" ? "An endpoint of Arietta's own on the network (" + id + "): the way there is in the path line; a report about its device is made on the computer it is on (arietta-endpoint --report).\n"
		                                          : std::string("Arietta plays into nothing here (it was started silent): there is no device to report on.\n"));
		const QString all = QString::fromStdString(without_ids(text + "\n" + app.toStdString()));
		QMetaObject::invokeMethod(this, [this, all] {
			report_ = all;
			reporting_ = false;
			emit reportChanged();
		}, Qt::QueuedConnection);
	});
}

void Playback::copyReport(bool events) const {
	if (qGuiApp && QGuiApplication::clipboard()) QGuiApplication::clipboard()->setText(events ? eventsText() : report_);
}

void Playback::remakeSession(bool silent) {
	if (!session_) return;
	noteDopDevice();
	const SessionState before = session_->state();
	const QJsonObject settings = settingsOfOutput();
	const Hearing heard = session_->close();
	session_.reset();
	QCoreApplication::sendPostedEvents(this, QEvent::MetaCall);
	makeSession(silent);
	takeSettingsOfOutput(settings);
	session_->take_over(before, heard, !silent);
	wake();
}

bool Playback::checkable() const {
	Route route = Route::Shared;
	return output_.kind == "default" || route_of(output_.kind.toStdString(), route);
}

void Playback::checkOutput(bool dsd) {
	if (checking_) return;
	if (!checkable()) {
		check_ = QStringLiteral("Only a sound device of this computer can be checked: not a player on the network, and not \"no sound\".\n");
		emit checkChanged();
		return;
	}
	if (state_.playing && !state_.paused) {
		check_ = QStringLiteral("Pause or stop the music first: the check needs the output to itself.\n");
		emit checkChanged();
		return;
	}
	if (checker_.joinable()) checker_.join();
	Route route = Route::Shared;
	route_of(output_.kind.toStdString(), route);
	const std::string id = output_.kind == "default" ? std::string() : output_.id.toStdString();
	CheckOptions options;
	options.dsd = dsd;
	options.dop = dsd && output_.dop;
	// The session lets go of the device for the check; the queue and the settings stay.
	remakeSession(true);
	options.output.default_device = default_device_;
	checking_ = true;
	check_stop_ = false;
	check_ = QStringLiteral("A silent check: digital silence in every format the output says it takes. Arietta plays nothing meanwhile.\n");
	emit checkChanged();
	checker_ = std::thread([this, route, id, options] {
		const auto said = [this](const std::string& line) {
			QMetaObject::invokeMethod(this, [this, line = text(line)] {
				check_ += line + QLatin1Char('\n');
				emit checkChanged();
			}, Qt::QueuedConnection);
		};
		const std::vector<CheckResult> results = check_device(route, id, options, said, check_stop_);
		const bool clean = !results.empty() && std::all_of(results.begin(), results.end(), [](const CheckResult& r) { return r.opened && r.findings.empty(); });
		const bool any = !results.empty();
		QMetaObject::invokeMethod(this, [this, clean, any] {
			checking_ = false;
			if (closing_) return;
			remakeSession(false);   // the device again
			check_ += any ? (clean ? QStringLiteral("Everything as asked.\n")
			                       : QStringLiteral("Something is not as asked (the lines with \"!\", and what was refused): worth a report, with this text and the report above.\n"))
			              : QString();
			emit checkChanged();
		}, Qt::QueuedConnection);
	});
}

void Playback::selfTest(const QString& capture) {
	if (checking_) return;
	if (!checkable()) {
		check_ = QStringLiteral("Only a sound device of this computer can be tested: not a player on the network, and not \"no sound\".\n");
		emit checkChanged();
		return;
	}
	if (state_.playing && !state_.paused) {
		check_ = QStringLiteral("Pause or stop the music first: the self-test needs the output to itself.\n");
		emit checkChanged();
		return;
	}
	if (checker_.joinable()) checker_.join();
	Route route = Route::Shared;
	route_of(output_.kind.toStdString(), route);
	const std::string id = output_.kind == "default" ? std::string() : output_.id.toStdString();
	SelfTestOptions options;
	options.capture = capture.toStdString();
	// As music plays now: the stages, their settings and the volume (taken before the session
	// is made anew on no output, which has the same).
	const std::function<void(Player&)> configure = session_->configuration();
	remakeSession(true);
	checking_ = true;
	self_testing_ = true;
	check_stop_ = false;
	check_ = text(self_test_warning(options.level_db)) + QLatin1Char('\n');
	emit checkChanged();
	checker_ = std::thread([this, route, id, options, configure] {
		const auto said = [this](const std::string& line) {
			QMetaObject::invokeMethod(this, [this, line = text(line)] {
				check_ += line + QLatin1Char('\n');
				emit checkChanged();
			}, Qt::QueuedConnection);
		};
		const std::vector<SelfTestResult> results = self_test(route, id, options, configure, said, check_stop_);
		const bool clean = !results.empty() && std::all_of(results.begin(), results.end(), [](const SelfTestResult& r) { return r.clean(); });
		const bool any = !results.empty();
		QMetaObject::invokeMethod(this, [this, clean, any] {
			checking_ = false;
			self_testing_ = false;
			if (closing_) return;
			remakeSession(false);   // the device again
			check_ += any ? (clean ? QStringLiteral("Every sample came back as it was sent: the way to the output is bit-perfect, with the settings in use.\n")
			                       : QStringLiteral("Not everything came back as it was sent (the lines with \"!\" say what became of it). Where the player's own words for the way say otherwise, that is worth a report, with this text and the report above.\n"))
			              : QString();
			emit checkChanged();
		}, Qt::QueuedConnection);
	});
}

void Playback::lookForCaptures() {
	if (closing_) return;
	if (capture_lister_.joinable()) capture_lister_.join();
	Route route = Route::Shared;
	const bool device = checkable();
	route_of(output_.kind.toStdString(), route);
	capture_lister_ = std::thread([this, route, device] {
		QVariantList list;
		if (device) {
			if (has_monitor(route)) list.append(QVariantMap{{"value", QString()}, {"text", tr("The sound system's own recording of this output")}});
			for (const DeviceCaps& c : list_inputs()) list.append(QVariantMap{{"value", text(c.id)}, {"text", text(c.name)}, {"note", text(c.id)}});
		}
		QMetaObject::invokeMethod(this, [this, list] {
			captures_ = list;
			captures_known_ = true;
			emit capturesChanged();
		}, Qt::QueuedConnection);
	});
}

void Playback::copyCheck() const {
	if (qGuiApp && QGuiApplication::clipboard()) QGuiApplication::clipboard()->setText(check_);
}

// Ending the session leaves the track that was being heard; whether that counts as a play is said
// from the player's thread and waits in this object's queue, which nobody empties any more once the
// app is closing. So it is emptied here, while those who hear of plays (alsoWhenListened) are there.
void Playback::endSession() {
	if (ended_) return;
	closing_ = true;
	check_stop_ = true;
	open_stop_ = true;
	giveUpLooks();
	state_ = session_->state();
	saveState();
	// (Kept a second time where something of an entry was heard that the next start goes on with: how
	// much, and whether that was a play, is known only when the session has ended.)
	heard_at_end_ = hearing_of_place(state_, session_->close());
	if (heard_at_end_.entry != 0) saveState();
	session_.reset();
	QCoreApplication::sendPostedEvents(this, QEvent::MetaCall);
	ended_ = true;
	// What is still asked for until this object goes (a media key, a phone) finds an empty session on
	// no output (makeSession). It is not looked at (sync): the queue and the place kept are those above,
	// also where the state is still written after this; and what was set for the output stays, of which
	// a new session begins without some.
	const arietta::MixLevels mix = mix_levels_;
	const arietta::DsdConversion dsd = dsd_to_pcm_;
	makeSession();
	mix_levels_ = mix;
	dsd_to_pcm_ = dsd;
}

Playback::~Playback() {
	closing_ = true;
	check_stop_ = true;
	giveUpLooks();
	if (checker_.joinable()) checker_.join();
	if (capture_lister_.joinable()) capture_lister_.join();
	if (lister_.joinable()) lister_.join();
	if (reporter_.joinable()) reporter_.join();
	for (const std::unique_ptr<Look>& l : looks_) l->thread.join();
	if (pairer_.joinable()) pairer_.join();
	cover_pool_.waitForDone();
	lyrics_stop_ = true;
	lyrics_pool_.waitForDone();
	open_stop_ = true;
	if (opener_.joinable()) opener_.join();
	endSession();
	queue_pool_.waitForDone();
	session_.reset();
	QCoreApplication::sendPostedEvents(this, QEvent::MetaCall);
	// (What was posted returns at once now; should anything of it have started a thread all the same.)
	if (lister_.joinable()) lister_.join();
	if (capture_lister_.joinable()) capture_lister_.join();
}

QString Playback::sourceOfNow() const { return state_.playing ? text(state_.now.codec + " · " + state_.now.source_format.describe()) : QString(); }

// The picture of the album shown: its address (which is another one when the picture is), and a file of it.
void Playback::showCoverOfAlbum(const QString& address) {
	cover_ = address;
	cover_file_.clear();
	if (cover_copies_.isEmpty()) {
		cover_file_ = library_->coverFileOfAlbum(album_id_);
	} else if (!cover_.isEmpty() && cover_ == copy_of_) {
		cover_file_ = copy_file_;          // the next track of the same album: the same picture, at once
	} else if (!cover_.isEmpty()) {
		cover_pool_.start([this, album = album_id_, of = cover_, file = library_->file(), copies = cover_copies_] {
			const QString copy = CoverProvider::copy_file(file, copies, album, 640);
			QMetaObject::invokeMethod(this, [this, of, copy] {
				if (of != cover_) return;
				copy_of_ = of;
				copy_file_ = copy;
				if (copy == cover_file_) return;
				cover_file_ = copy;
				emit coverFileChanged();
			}, Qt::QueuedConnection);
		});
	}
}

void Playback::wake() {
	if (waking_.exchange(true)) return;            // one look takes in everything that happened meanwhile
	QMetaObject::invokeMethod(this, [this] {
		waking_ = false;
		sync();
	}, Qt::QueuedConnection);
}

void Playback::sync() {
	// A look that was asked for by a session that is gone meanwhile (the app is closing, or the
	// output is being changed) has nothing to look at.
	if (!session_ || ended_) return;
	noteDopDevice();
	if (const QString less = sentLess(); less != sent_less_) {
		sent_less_ = less;
		emit sentLessChanged();
	}
	SessionState was = std::move(state_);
	state_ = session_->state(was.queue_version);
	// The queue is handed over only when it is another one (it may be a whole library).
	const bool same_queue = state_.queue_kept;
	if (same_queue) state_.queue = std::move(was.queue);
	recordChanges(was);

	// How high the pictures of the frequencies reach. (What stands still keeps its scale; of a stream for a receiver nothing is drawn.)
	if (state_.playing && state_.now.source_format.rate) sound_->setFileRate(state_.now.source_format.rate);

	// The entry the bar shows and the queue marks: the one being heard, or the one "play" would go on with.
	const int shown = state_.playing ? state_.current : state_.resume;
	const int shown_before = was.playing ? was.current : was.resume;

	// The queue: new rows only if its entries changed, otherwise just which one plays.
	bool same = same_queue;
	if (!same) {
		same = was.queue.size() == state_.queue.size();
		for (size_t i = 0; same && i < state_.queue.size(); ++i) same = was.queue[i].id == state_.queue[i].id;
	}
	if (!same) {
		QVector<QVariantList> rows;
		for (size_t i = 0; i < state_.queue.size(); ++i) {
			const QueueItem& q = state_.queue[i];
			rows.push_back({(qint64)q.id, text(q.title), text(q.artist), text(q.album), q.seconds, (int)i == shown, (qint64)q.library_track});
		}
		// Only what changed, so that the queue's page stays where it is (entries are told apart by
		// their ids; a new order, as shuffling makes, is a new list).
		queue_.update(std::move(rows));
	} else {
		if (!same_queue) {
			// The same entries under new names (a disc's names came after it was queued).
			for (size_t i = 0; i < state_.queue.size(); ++i) {
				const QueueItem &q = state_.queue[i], &before = was.queue[i];
				if (q.title != before.title) queue_.set((int)i, "title", text(q.title));
				if (q.artist != before.artist) queue_.set((int)i, "artist", text(q.artist));
				if (q.album != before.album) queue_.set((int)i, "album", text(q.album));
			}
		}
		if (shown_before != shown) {
			queue_.set(shown_before, "current", false);
			queue_.set(shown, "current", true);
		}
	}
	if (!same || was.shuffle_mode != state_.shuffle_mode) {
		state_dirty_ = true;
		emit queueChanged();
	}

	const qint64 shown_entry = shown >= 0 && shown < (int)state_.queue.size() ? (qint64)state_.queue[(size_t)shown].id : 0;
	// A place asked for is shown until the session reports one near it (from a little before to a
	// few seconds after: the music goes on meanwhile), another entry is heard, or two seconds pass.
	if (seek_target_ >= 0) {
		const double at = state_.playing ? state_.position : state_.resume_seconds;
		if ((at >= seek_target_ - 0.3 && at <= seek_target_ + 3.0) || shown_entry != seek_entry_ || seek_clock_.elapsed() > 2000) seek_target_ = -1;
	}
	// Where the music is was said anew (or it is another track, or a pause began or ended): the
	// time since then is counted from here.
	if (was.position != state_.position || was.paused != state_.paused || was.playing != state_.playing || shown_entry != shown_entry_) since_position_.restart();
	// What a station says it plays now: the song is the title, the station the album.
	const auto station_names = [&](const QueueItem& q) {
		const TrackInfo& said = state_.now.info;
		const bool songs = state_.playing && !said.title.empty();
		title_ = text(songs ? said.title : !q.title.empty() ? q.title : said.album);
		artist_ = text(songs ? said.artist : std::string());
		album_title_ = text(songs ? (!q.title.empty() ? q.title : said.album) : said.album != q.title ? said.album : std::string());
	};
	if (shown_entry != shown_entry_ || was.playing != state_.playing || was.now.codec != state_.now.codec) {
		shown_entry_ = shown_entry;
		title_.clear();
		artist_.clear();
		album_title_.clear();
		live_ = false;
		cover_.clear();
		cover_file_.clear();
		source_text_.clear();
		album_id_ = track_id_ = 0;
		disc_id_.clear();
		disc_track_ = -1;
		if (shown_entry) {
			const QueueItem& q = state_.queue[(size_t)shown];
			// The library's names where the track is of the library, the file's own otherwise.
			title_ = text(!q.title.empty() ? q.title : state_.now.info.title);
			artist_ = text(!q.artist.empty() ? q.artist : state_.now.info.artist);
			album_title_ = text(!q.album.empty() ? q.album : state_.now.info.album);
			// A station; a file on a web server says how long it is, and is no station.
			live_ = is_stream_url(q.ref.path) && !(state_.playing && state_.now.duration > 0);
			if (live_) station_names(q);
			if (const QString picture = pictureOf(q); !picture.isEmpty()) {
				cover_ = QUrl::fromLocalFile(picture).toString();
				cover_file_ = picture;
			}
			if (std::string device, disc; parse_cd_path(q.ref.path, device, disc)) {
				disc_id_ = text(disc);
				disc_track_ = q.ref.subtrack;
			}
			if (q.library_track) {
				track_id_ = q.library_track;
				album_id_ = library_->albumOfTrack(q.library_track);
				if (album_id_) showCoverOfAlbum(library_->coverOfAlbum(album_id_));
			}
			source_text_ = sourceOfNow();
		}
		emit trackChanged();
	} else if (shown_entry && state_.playing && source_text_ != sourceOfNow()) {
		source_text_ = sourceOfNow();      // a recording that goes on in another kind of audio
		emit trackChanged();
	} else if (shown_entry && live_) {
		const QueueItem& q = state_.queue[(size_t)shown];
		const QString title = title_, artist = artist_, album = album_title_;
		station_names(q);
		if (title != title_ || artist != artist_ || album != album_title_) emit trackChanged();
	} else if (shown_entry && !same_queue) {
		const QueueItem& q = state_.queue[(size_t)shown];
		if (!q.title.empty() && (text(q.title) != title_ || text(q.artist) != artist_ || text(q.album) != album_title_)) {
			title_ = text(q.title);
			artist_ = text(q.artist);
			album_title_ = text(q.album);
			emit trackChanged();
		}
	}
	if (was.playing != state_.playing || was.paused != state_.paused || was.repeat != state_.repeat || was.volume_db != state_.volume_db || was.level != state_.level) {
		state_dirty_ = true;
		emit statusChanged();
	}
	lookForLyrics(shown_entry ? &state_.queue[(size_t)shown].ref : nullptr);
	followLyrics();
	lookForStraightWay();
	emit progressChanged();
}

bool Playback::heardTrack(TrackRef* ref, qint64* entry, double* seconds) const {
	if (!state_.playing || state_.current < 0 || (size_t)state_.current >= state_.queue.size()) return false;
	const QueueItem& item = state_.queue[(size_t)state_.current];
	*ref = item.ref;
	*entry = (qint64)item.id;
	// (The session says where the music is four times a second; in between, the clock.)
	*seconds = state_.position + (state_.paused ? 0.0 : since_position_.elapsed() / 1000.0 * pace());
	return true;
}

void Playback::relocateLyrics(const std::string& from, const std::string& to, const std::vector<TrackRef>& relative) {
	QJsonObject shifts = settings_.value(QStringLiteral("lyricsShifts")).toObject();
	const QDir folder(lyrics_dir_);
	const bool have_files = folder.exists();
	const bool have_shifts = !shifts.empty();
	if (!have_files && !have_shifts && lyrics_key_.empty()) return;
	const std::string old_base = from == "/" ? from : from + "/", new_base = to == "/" ? to : to + "/";
	TrackRef current;
	for (const TrackRef& inside : relative) {
		TrackRef ref = inside;
		ref.path = old_base + inside.path;
		const QString old_key = kept_lyrics_name(ref);
		const bool active = !lyrics_key_.empty() && old_key.toStdString() == lyrics_key_;
		const bool saved = have_files && QFileInfo::exists(folder.filePath(old_key));
		// Embedded or adjacent lyrics can have a timing adjustment without a saved file.
		if (!saved && !active && !shifts.contains(old_key)) continue;
		ref.path = new_base + inside.path;
		const QString new_key = kept_lyrics_name(ref);
		if (saved && !QFileInfo::exists(folder.filePath(new_key))) QFile::rename(folder.filePath(old_key), folder.filePath(new_key));
		if (shifts.contains(old_key) && !shifts.contains(new_key)) shifts.insert(new_key, shifts.take(old_key));
		if (active) {
			current = lyrics_ref_;
			current.path = ref.path;
		}
	}
	if (have_shifts) setSetting(QStringLiteral("lyricsShifts"), shifts.toVariantMap());
	if (!current.path.empty()) lookForLyrics(&current);
}

void Playback::lookForLyrics(const TrackRef* ref) {
	// A station has no words of one song (its songs change under one address).
	const bool fits = ref && !ref->path.empty() && !is_stream_url(ref->path);
	const std::string key = fits ? kept_lyrics_name(*ref).toStdString() : std::string();
	if (key == lyrics_key_) return;
	lyrics_key_ = key;
	lyrics_ref_ = fits ? *ref : TrackRef{};
	lyrics_shift_ = fits ? settings_.value(QStringLiteral("lyricsShifts")).toObject().value(QString::fromStdString(key)).toDouble() : 0;
	const unsigned generation = ++lyrics_generation_;
	if (!lyrics_.empty()) {
		lyrics_ = Lyrics{};
		lyrics_list_.clear();
		emit lyricsChanged();
	}
	if (key.empty()) return;
	lyrics_pool_.start([this, wanted = *ref, generation, kept = lyrics_dir_ + QLatin1Char('/') + QString::fromStdString(key)] {
		// "Next" pressed five times: only the last track's words are looked for.
		const auto given_up = [this, generation] { return lyrics_stop_ || generation != lyrics_generation_; };
		if (given_up()) return;
		// The file's own words (a file of many tracks has none of one of them: see lyrics.h), else
		// those looked up online for this track.
		Lyrics found = wanted.subtrack < 0 ? find_lyrics(wanted, {}, given_up) : Lyrics{};
		if (found.empty() && !given_up()) {
			QFile file(kept);
			if (file.size() <= (1 << 20) && file.open(QIODevice::ReadOnly)) {
				const QByteArray bytes = file.readAll();
				found = parse_lyrics(std::string_view(bytes.constData(), (size_t)bytes.size()));
				found.from = "LRCLIB";
			}
		}
		if (given_up()) return;
		QMetaObject::invokeMethod(this, [this, generation, found = std::move(found)] {
			if (generation != lyrics_generation_) return;
			if (found.empty() && lyrics_.empty()) return;
			lyrics_ = found;
			showLyrics();
		}, Qt::QueuedConnection);
	});
}

void Playback::showLyrics() {
	lyrics_list_.clear();
	for (const LyricLine& line : lyrics_.lines) {
		lyrics_list_.push_back(QVariantMap{{QStringLiteral("at"), line.at >= 0 ? std::max(0.0, line.at + lyrics_shift_) : line.at}, {QStringLiteral("text"), text(line.text)}});
	}
	emit lyricsChanged();
	followLyrics();
}

void Playback::lookForLyricsAgain() {
	if (lyrics_key_.empty()) return;
	const TrackRef ref = lyrics_ref_;
	lyrics_key_.clear();
	lookForLyrics(&ref);
}

bool Playback::lyricsRef(TrackRef& out) const {
	if (lyrics_key_.empty()) return false;
	out = lyrics_ref_;
	return true;
}

void Playback::shiftLyrics(double by) {
	if (lyrics_key_.empty()) return;
	const double shift = by == 0 ? 0 : std::clamp(std::round((lyrics_shift_ + by) * 20) / 20, -60.0, 60.0);
	if (shift == lyrics_shift_) return;
	lyrics_shift_ = shift;
	// Kept per track, by the same name as words looked up (no path in the state file); a few
	// hundred at most, the oldest let go.
	QJsonObject shifts = settings_.value(QStringLiteral("lyricsShifts")).toObject();
	const QString key = QString::fromStdString(lyrics_key_);
	shifts.remove(key);
	while (shifts.size() >= 500) shifts.remove(shifts.begin().key());
	if (shift != 0) shifts.insert(key, shift);
	setSetting(QStringLiteral("lyricsShifts"), shifts.toVariantMap());
	showLyrics();
}

void Playback::followLyrics() {
	lyric_timer_.stop();
	int line = -1;
	if (lyrics_.timed && (state_.playing || waiting())) {
		double at = position();
		const bool runs = state_.playing && !state_.paused;
		if (runs) at += since_position_.elapsed() / 1000.0 * pace();
		at -= lyrics_shift_;                 // the file's own time
		line = lyrics_.line_at(at);
		// The next line's time, if the music is on its way there.
		if (runs) {
			for (size_t next = (size_t)(line + 1); next < lyrics_.lines.size(); ++next) {
				if (lyrics_.lines[next].at <= at) continue;        // lines without a time, at the top
				lyric_timer_.start((int)std::min(600000.0, (lyrics_.lines[next].at - at) / pace() * 1000.0 + 1.0));
				break;
			}
		}
	}
	if (line == lyric_line_) return;
	lyric_line_ = line;
	emit lyricLineChanged();
}

void Playback::say(const QString& what) {
	message_timer_.stop();
	if (!message_action_.isEmpty()) {
		message_action_.clear();
		emit messageActionChanged();
	}
	if (message_ == what) return;
	message_ = what;
	emit messageChanged();
}

void Playback::note(const QString& what) {
	say(what);
	// Long enough to read it twice, and no longer: it is about a moment that passes (a
	// conversion that began, a line of a profile left out), and a bar that still says so an
	// hour later says something that is no longer true.
	if (!what.isEmpty()) message_timer_.start(note_time_ > 0 ? note_time_ : std::clamp(6000 + 70 * (int)what.size(), 8000, 20000));
}

void Playback::dismissMessage() { say({}); }

void Playback::playAlbum(qint64 album, int index, bool otherForm) {
	start(library_->albumItems(album, otherForm), (size_t)std::max(index, 0));
}

void Playback::playAlbums(const QString& which, int how) {
	std::vector<size_t> starts;
	std::vector<QueueItem> items = library_->albumsItems(which, &starts);
	if (items.empty()) return;
	session_->set_shuffle_mode(how == 2 ? Shuffle::Albums : how == 1 ? Shuffle::Tracks : Shuffle::Off);
	// At random, it begins somewhere: with any track, or with any album's first.
	size_t first = 0;
	if (how == 1) first = (size_t)QRandomGenerator::global()->bounded((quint32)items.size());
	else if (how == 2) first = starts[(size_t)QRandomGenerator::global()->bounded((quint32)starts.size())];
	const size_t count = items.size(), albums = starts.size();
	start(std::move(items), first, false);
	const QString which_ = tr("%n album(s)", "", (int)albums) + QStringLiteral(" (") + tr("%n track(s)", "", (int)count) + QLatin1Char(')');
	note(how == 2 ? tr("%1 at random, each from its first track to its last.").arg(which_)
	     : how == 1 ? tr("%1 with their tracks at random.").arg(which_) : tr("%1 one after the other.").arg(which_));
}

void Playback::toQueue(std::vector<QueueItem> items, bool next) {
	if (items.empty() || !session_) return;
	// What it was, as briefly as it can be said: the track, the album if it is all of one, or how many.
	const size_t count = items.size();
	const bool one_album = !items[0].album.empty() && std::all_of(items.begin(), items.end(), [&](const QueueItem& i) { return i.album == items[0].album; });
	const QString what = count == 1 ? tr("\u201c%1\u201d").arg(text(items[0].title))
	                     : one_album ? tr("\u201c%1\u201d (%n track(s))", "", (int)count).arg(text(items[0].album)) : tr("%n track(s)", "", (int)count);
	if (next) session_->play_next(std::move(items));
	else session_->append(std::move(items));
	note(next ? tr("%1 will play next.").arg(what) : tr("%1 added to the end of the queue.").arg(what));
}

void Playback::playItems(std::vector<QueueItem> items, size_t first) { start(std::move(items), first); }

void Playback::start(std::vector<QueueItem> items, size_t first, bool chosen) {
	if (items.empty() || !session_ || busyChecking()) return;
	++choices_;
	first = std::min(first, items.size() - 1);
	const QueueItem item = items[first];
	const double from = chosen ? goOnFrom(item) : 0;
	session_->play(std::move(items), first, from);
	sayGoingOn(item, from);
}

double Playback::goOnFrom(const QueueItem& item) {
	if (item.library_track <= 0 || !setting(QStringLiteral("goOn"), true).toBool()) return 0;
	const double from = library_->leftOff(item.library_track);
	return item.seconds <= 0 || from < item.seconds ? from : 0;   // (a file that has become shorter since)
}

void Playback::sayGoingOn(const QueueItem& item, double from) {
	if (from <= 0) return;
	note(tr("\u201c%1\u201d goes on at %2, where it was left. \u201cPrevious\u201d takes it back to its beginning.").arg(text(item.title), LibraryStore::timeText(from)));
}

void Playback::renameEntries(const std::function<bool(QueueItem&)>& change) {
	if (session_) session_->rename(change);
}

// A disc's picture goes by the disc, whichever drive it is in.
static QString picture_key(const QString& path) {
	std::string device, disc;
	return parse_cd_path(path.toStdString(), device, disc) ? QStringLiteral("cdda://") + text(disc) : path;
}

void Playback::setPictureOf(const QString& path, const QString& file) {
	const QString key = picture_key(path);
	if (file.isEmpty()) pictures_of_.remove(key);
	else pictures_of_.insert(key, file);
	// What is shown now may be one of them (heard, or waiting to go on after a start).
	if (const QueueItem* q = shownEntry(); q && picture_key(text(q->ref.path)) == key) lookAtPictureShown();
}

void Playback::setDiscPictures(std::function<QString(const QString& disc)> kept) {
	disc_picture_ = std::move(kept);
	if (const QueueItem* q = shownEntry(); q && is_cd_path(q->ref.path)) lookAtPictureShown();
}

QString Playback::pictureOf(const QueueItem& q) const {
	if (q.library_track) return {};
	const auto known = pictures_of_.constFind(picture_key(text(q.ref.path)));
	if (known != pictures_of_.constEnd()) return *known;
	std::string device, disc;
	return disc_picture_ && parse_cd_path(q.ref.path, device, disc) ? disc_picture_(text(disc)) : QString();
}

const QueueItem* Playback::shownEntry() const {
	const int shown = state_.playing ? state_.current : state_.resume;
	return shown_entry_ && shown >= 0 && (size_t)shown < state_.queue.size() ? &state_.queue[(size_t)shown] : nullptr;
}

void Playback::lookAtPictureShown() {
	const QueueItem* q = shownEntry();
	if (!q || q->library_track) return;
	cover_file_ = pictureOf(*q);
	cover_ = cover_file_.isEmpty() ? QString() : QUrl::fromLocalFile(cover_file_).toString();
	emit trackChanged();
	emit coverFileChanged();
	emit progressChanged();      // (the song that waits to go on has it too)
}

void Playback::queueAlbum(qint64 album, bool next, bool otherForm) { toQueue(library_->albumItems(album, otherForm), next); }

void Playback::playTracks(const QVariantList& tracks, int index) {
	QList<qint64> ids;
	for (const QVariant& t : tracks) ids.push_back(t.toLongLong());
	start(library_->trackItems(ids), (size_t)std::max(index, 0));
}

void Playback::playShownTracks(int row, int how) {
	std::vector<QueueItem> items = library_->shownTracksItems();
	if (items.empty() || !session_) return;
	session_->set_shuffle_mode(how == 1 ? Shuffle::Tracks : Shuffle::Off);
	size_t first = (size_t)std::clamp(row, 0, (int)items.size() - 1);
	if (how == 1) first = (size_t)QRandomGenerator::global()->bounded((quint32)items.size());
	start(std::move(items), first, how != 1);
}

void Playback::queueTrack(qint64 track, bool next) { toQueue(library_->trackItems({track}), next); }
void Playback::queueTracks(const QVariantList& tracks, bool next) {
	QList<qint64> ids;
	for (const QVariant& t : tracks) ids.push_back(t.toLongLong());
	toQueue(library_->trackItems(ids), next);
}

void Playback::playFolder(const QString& key, int row, bool below) {
	start(library_->folderItems(key, below), (size_t)std::max(row, 0));
}

void Playback::queueFolder(const QString& key, bool next, bool below) { toQueue(library_->folderItems(key, below), next); }

void Playback::playStation(const QString& url, const QString& name) {
	if (session_ && !busyChecking()) session_->play({station_item(url.toStdString(), name.toStdString())}, 0);
}

void Playback::queueStation(const QString& url, const QString& name, bool next) { toQueue({station_item(url.toStdString(), name.toStdString())}, next); }

void Playback::playPlaylist(qint64 playlist, int row, qint64 entry) {
	int first = std::max(row, 0);
	std::vector<QueueItem> items = library_->playlistItems(playlist, &first, entry);
	start(std::move(items), (size_t)first);
}

void Playback::queuePlaylist(qint64 playlist, bool next) { toQueue(library_->playlistItems(playlist), next); }

QStringList Playback::pathsOf(const QList<QUrl>& what) {
	QStringList paths;
	for (const QUrl& url : what) {
		// From a file manager these are addresses of files; typed on a command line, plain names.
		if (url.isLocalFile()) paths.push_back(url.toLocalFile());
		else if (url.scheme().isEmpty() && !url.path().isEmpty()) paths.push_back(url.path());
		else if (is_stream_url(url.toString().toStdString())) paths.push_back(url.toString());     // a station
	}
	if (paths.isEmpty() && !what.isEmpty()) say(tr("Arietta plays files and stations of internet radio; %1 is neither.").arg(what.first().toDisplayString()));
	return paths;
}

void Playback::open(const QList<QUrl>& what, int how) { openPaths(pathsOf(what), how); }
void Playback::openPaths(const QStringList& paths, int how) { read(paths, how, 0); }

void Playback::openTogether(const QStringList& paths, int how) {
	if (paths.isEmpty()) return;
	how = std::clamp(how, 0, 2);
	together_[how] += paths;
	together_timer_.start(500);
}
void Playback::addToPlaylist(qint64 playlist, const QList<QUrl>& what) {
	if (playlist != 0) read(pathsOf(what), 1, playlist);
}

void Playback::read(const QStringList& paths, int how, qint64 playlist) {
	if (paths.isEmpty()) return;
	OpenRequest request;
	for (const QString& path : paths) request.paths.push_back(path.toStdString());
	request.how = how;
	request.playlist = playlist;
	{
		std::lock_guard lock(open_mutex_);
		// "Play this" takes the place of whatever was handed over to be played before and is
		// still being read. What is meant for a playlist is read to its end whatever is played.
		if (how == 0 && playlist == 0) {
			open_waiting_.erase(std::remove_if(open_waiting_.begin(), open_waiting_.end(), [](const OpenRequest& r) { return r.playlist == 0; }), open_waiting_.end());
			++open_generation_;
		}
		request.generation = open_generation_;
		open_waiting_.push_back(std::move(request));
		if (open_busy_) return;                        // the thread at work takes it next
		open_busy_ = true;
	}
	if (opener_.joinable()) opener_.join();
	opening_ = true;
	emit openingChanged();
	opener_ = std::thread([this, file = library_->file()] {
		// Like the scan: a connection to the library of its own. Without one every file is read.
		std::unique_ptr<Library> library;
		try {
			library = std::make_unique<Library>(file);
		} catch (const std::exception&) {
		}
		for (;;) {
			OpenRequest request;
			{
				std::lock_guard lock(open_mutex_);
				if (open_waiting_.empty() || open_stop_) {
					open_busy_ = false;
					break;
				}
				request = std::move(open_waiting_.front());
				open_waiting_.pop_front();
			}
			OpenOptions options;
			const bool for_playlist = request.playlist != 0;
			options.cancelled = [this, for_playlist, generation = request.generation] { return open_stop_ || (!for_playlist && open_generation_ != generation); };
			OpenedPaths got;
			try {
				got = open_paths(library.get(), request.paths, options);
			} catch (const std::exception& e) {
				got.problems.emplace_back(request.paths.front(), e.what());
			}
			if (got.cancelled) continue;
			QMetaObject::invokeMethod(this, [this, got = std::move(got), how = request.how, generation = request.generation, playlist = request.playlist] {
				if (playlist != 0) takeForPlaylist(got, playlist);
				// Read to its end, and then "play this" was asked for something else before this was looked at: given up like the rest.
				else if (generation == open_generation_) takeOpened(got, how);
			}, Qt::QueuedConnection);
		}
		QMetaObject::invokeMethod(this, [this] {
			{
				std::lock_guard lock(open_mutex_);
				if (open_busy_) return;                // at work again already
			}
			opening_ = false;
			emit openingChanged();
		}, Qt::QueuedConnection);
	});
}

// What could not be read is said; true if anything was.
bool Playback::problemsSaid(const OpenedPaths& got) {
	if (got.problems.empty()) return false;
	const auto& [path, why] = got.problems.front();
	QString said = QStringLiteral("%1: %2").arg(QFileInfo(text(path)).fileName(), EngineWords::of(why));
	if (got.problems.size() > 1) said += QLatin1Char(' ') + tr("(and %n more that could not be played)", "", (int)got.problems.size() - 1);
	say(said);
	return true;
}

void Playback::takeOpened(const OpenedPaths& got, int how) {
	if (!session_ || closing_) return;
	if (!problemsSaid(got) && got.items.empty()) say(tr("Nothing in what was handed over is music Arietta plays."));
	if (!got.items.empty()) {
		// What could not be read has been said and stays; what was added is said otherwise.
		if (how != 0 && !got.problems.empty()) {
			if (how == 2) session_->play_next(got.items);
			else session_->append(got.items);
		} else if (how != 0) {
			toQueue(got.items, how == 2);
		} else {
			start(got.items, 0);
		}
	}
	emit opened((int)got.items.size());
}

void Playback::takeForPlaylist(const OpenedPaths& got, qint64 playlist) {
	// Files dropped or chosen are put in as they are; what was in the playlist already is said.
	const int there = got.items.empty() ? 0 : library_->addItemsToPlaylist(playlist, got.items);
	if (!problemsSaid(got)) {
		if (got.items.empty()) say(tr("Nothing in what was handed over is music Arietta plays."));
		else if (there > 0 && got.items.size() == 1) note(tr("The track was added to the playlist. It was in it already, and is in it twice now."));
		else if (there > 0) note(tr("%n track(s) were added to the playlist. %1 of them were in it already, and are in it twice now.", "", (int)got.items.size()).arg(there));
		else note(tr("%n track(s) were added to the playlist.", "", (int)got.items.size()));
	}
	emit opened((int)got.items.size());
}

bool Playback::eventFilter(QObject* watched, QEvent* event) {
	if (event->type() == QEvent::LanguageChange && watched == QCoreApplication::instance()) retranslate_.start();
	return QObject::eventFilter(watched, event);
}

QVariant Playback::setting(const QString& name, const QVariant& otherwise) const {
	const QJsonValue kept = settings_.value(name);
	return kept.isUndefined() || kept.isNull() ? otherwise : kept.toVariant();
}

void Playback::setSetting(const QString& name, const QVariant& value) {
	const QJsonValue now = QJsonValue::fromVariant(value);
	if (settings_.value(name) == now) return;
	settings_[name] = now;
	if (name == QLatin1String("noiseShaping")) set_noise_shaping(value.toBool());     // heard at once (dither.h)
	state_dirty_ = true;
	emit settingChanged(name);
	saveState();
}

void Playback::addQueueToPlaylist(qint64 playlist, bool leaveOutThere) {
	if (!state_.queue.empty()) library_->addItemsToPlaylist(playlist, state_.queue, leaveOutThere);
}

QVariantMap Playback::queueAlreadyIn(qint64 playlist) {
	const int there = state_.queue.empty() ? 0 : library_->itemsInPlaylist(playlist, state_.queue);
	return {{QStringLiteral("there"), there}, {QStringLiteral("of"), (int)state_.queue.size()}};
}

qint64 Playback::saveQueueAsPlaylist(const QString& name) {
	if (state_.queue.empty()) return 0;
	const qint64 playlist = library_->newPlaylist(name);
	if (playlist != 0) library_->addItemsToPlaylist(playlist, state_.queue);
	return playlist;
}

void Playback::playEntry(qint64 entry) {
	if (busyChecking()) return;
	++choices_;
	// From where it was left, as when it is played from its album's page.
	const auto chosen = std::find_if(state_.queue.begin(), state_.queue.end(), [&](const QueueItem& q) { return q.id == (uint64_t)entry; });
	const double from = chosen != state_.queue.end() ? goOnFrom(*chosen) : 0;
	session_->play_entry((uint64_t)entry, from);
	if (chosen != state_.queue.end()) sayGoingOn(*chosen, from);
}
void Playback::removeEntry(qint64 entry) { session_->remove((uint64_t)entry); }
void Playback::moveEntry(qint64 entry, int to) { session_->move((uint64_t)entry, (size_t)std::max(to, 0)); }

namespace {

std::vector<uint64_t> entry_ids(const QVariantList& entries) {
	std::vector<uint64_t> ids;
	ids.reserve((size_t)entries.size());
	for (const QVariant& e : entries)
		if (const qint64 id = e.toLongLong(); id > 0) ids.push_back((uint64_t)id);
	return ids;
}

}  // namespace

void Playback::removeEntries(const QVariantList& entries) {
	const std::vector<uint64_t> ids = entry_ids(entries);
	if (ids.empty() || !session_) return;
	if (const size_t went = session_->remove(ids)) note(tr("%n track(s) taken out of the queue.", "", (int)went));
}

void Playback::moveEntriesNext(const QVariantList& entries) {
	const std::vector<uint64_t> ids = entry_ids(entries);
	if (ids.empty() || !session_) return;
	if (const size_t moved = session_->move_next(ids)) note(tr("%n track(s) will play next.", "", (int)moved));
}

void Playback::rateTracks(const QVariantList& tracks, int rating) {
	const int count = library_->rateTracks(tracks, rating);
	if (count == 0) return;
	rating = std::clamp(rating, 0, 10);
	if (rating == 0) note(tr("The ratings of %n track(s) taken away.", "", count));
	else note(tr("%n track(s) rated %1 of 5.", "", count).arg(QLocale().toString(rating / 2.0, 'g', 2)));
}
void Playback::clearQueue() { session_->clear(); }

void Playback::togglePause() {
	// With nothing playing, the key goes on where the listener was (or at the queue's beginning).
	if (!state_.playing) {
		if (!busyChecking()) session_->resume();
	} else {
		session_->toggle_pause();
	}
}

void Playback::stop() {
	++choices_;
	session_->halt();
}
void Playback::setLevelMode(int mode) {
	const LevelMode level = mode == 1 ? LevelMode::Track : mode == 2 ? LevelMode::Album : mode == 3 ? LevelMode::Auto : LevelMode::Off;
	session_->set_level(level);
	library_->keepMeasured(level != LevelMode::Off);
	// A preset saved before the next queued session update must see the new selection.
	if (state_.level != level) {
		state_.level = level;
		emit statusChanged();
		emit progressChanged();
	}
	state_dirty_ = true;
}

void Playback::setDeemphasis(bool on) {
	session_->set_deemphasis(on);
	state_dirty_ = true;
}

void Playback::setCrossfade(double seconds, bool withinAlbums) {
	session_->set_crossfade({std::clamp(seconds, 0.0, kLongestCrossfade), withinAlbums});
	state_dirty_ = true;
}

bool Playback::speedPossible() const { return speed_available(); }

bool Playback::talkNow() const { return state_.playing && state_.now.talk; }

double Playback::pace() const { return live_ ? 1.0 : speedOf(talkNow()).speed; }

namespace {

// A number as the listener's language writes it, with no figures it does not need: 1.5, 1.25, 2.
QString few_figures(double x) { return QLocale().toString(x, 'g', 3); }

// The speeds a step goes through.
constexpr double kSpeeds[] = {0.25, 0.5, 0.6, 0.7, 0.75, 0.8, 0.85, 0.9, 0.95, 1.0, 1.05, 1.1, 1.15, 1.2, 1.25, 1.3, 1.4, 1.5, 1.6, 1.75, 2.0, 2.25, 2.5, 3.0, 3.5, 4.0};

}  // namespace

QString Playback::speedWords() const { return speedWordsOf(state_.speed); }
QString Playback::talkWords() const { return speedWordsOf(state_.talk_speed); }

QString Playback::speedWordsOf(const SpeedSetting& s) const {
	if (!s.on()) return {};
	const QString pitch = s.semitones == 0 ? QString()
	                      : s.semitones > 0 ? tr("%1 semitone(s) higher", "", std::fabs(s.semitones) == 1 ? 1 : 2).arg(few_figures(s.semitones))
	                                        : tr("%1 semitone(s) lower", "", std::fabs(s.semitones) == 1 ? 1 : 2).arg(few_figures(-s.semitones));
	if (s.speed == 1.0) return tr("At its own speed, %1.").arg(pitch);
	if (pitch.isEmpty()) return tr("At %1 times its speed, at its own pitch.").arg(few_figures(s.speed));
	return tr("At %1 times its speed, %2.").arg(few_figures(s.speed), pitch);
}

QString Playback::speedShort() const {
	const bool talk = talkNow();
	const bool on = speedOf(talk).on();
	const SpeedSetting& s = on ? speedOf(talk) : talk ? talk_back_ : speed_back_;
	if (!s.on()) return {};
	const QString pitch = s.semitones > 0 ? QStringLiteral("+") + few_figures(s.semitones) : QStringLiteral("−") + few_figures(-s.semitones);
	// Switched off, the word says so: "pitch −1" by itself, unlit, was read as the pitch now
	// (2026-12-10). A click brings it back.
	if (s.semitones == 0) return on ? tr("speed %1×").arg(few_figures(s.speed)) : tr("speed %1× off").arg(few_figures(s.speed));
	if (s.speed == 1.0) return on ? tr("pitch %1").arg(pitch) : tr("pitch %1 off").arg(pitch);
	return on ? tr("speed %1×, pitch %2").arg(few_figures(s.speed), pitch) : tr("speed %1×, pitch %2 off").arg(few_figures(s.speed), pitch);
}

void Playback::changeSpeed(const SpeedSetting& to, bool said, bool talk) {
	if (!session_ || !speed_available()) return;
	const SpeedSetting next = to.held();
	session_->set_speed(next, talk);
	if (next.on()) (talk ? talk_back_ : speed_back_) = next;
	state_dirty_ = true;
	if (said && talk) note(next.on() ? tr("Audiobooks and podcasts now: %1").arg(speedWordsOf(next)) : tr("Audiobooks and podcasts now: as recorded."));
	else if (said) note(next.on() ? tr("Now: %1").arg(speedWordsOf(next)) : tr("Now: as recorded."));
}

void Playback::setSpeed(double speed) {
	SpeedSetting s = state_.speed;
	s.speed = speed;
	changeSpeed(s, false);
}

void Playback::setTalkSpeed(double speed) {
	SpeedSetting s = state_.talk_speed;
	s.speed = speed;
	changeSpeed(s, false, true);
}

void Playback::setSpeedNow(double speed) {
	const bool talk = talkNow();
	SpeedSetting s = speedOf(talk);
	s.speed = speed;
	changeSpeed(s, false, talk);
}

void Playback::setPitch(double semitones) {
	SpeedSetting s = state_.speed;
	s.semitones = semitones;
	changeSpeed(s, false);
}

void Playback::stepSpeed(int direction, bool said) { stepSpeedOf(talkNow(), direction, said); }

void Playback::stepSpeedOf(bool talk, int direction, bool said) {
	SpeedSetting s = speedOf(talk);
	double to = s.speed;
	if (direction > 0) {
		for (const double x : kSpeeds)
			if (x > s.speed + 1e-9) {
				to = x;
				break;
			}
	} else {
		for (auto x = std::rbegin(kSpeeds); x != std::rend(kSpeeds); ++x)
			if (*x < s.speed - 1e-9) {
				to = *x;
				break;
			}
	}
	s.speed = to;
	changeSpeed(s, said, talk);
}

void Playback::toggleSpeed(bool said) {
	const bool talk = talkNow();
	changeSpeed(speedOf(talk).on() ? SpeedSetting{} : talk ? talk_back_ : speed_back_, said, talk);
}

void Playback::setLevelTarget(double lufs) {
	// The levels offered; anything else (a state file written by hand) is ReplayGain's.
	const double target = lufs == -23 || lufs == -14 ? lufs : kReferenceLufs;
	session_->set_level_target(target);
	if (state_.level_target != target) {
		state_.level_target = target;
		emit progressChanged();
	}
	state_dirty_ = true;
}

QStringList Playback::eqProfiles() const {
	QStringList names;
	for (const QString& file : QDir(eq_dir_).entryList({QStringLiteral("*.txt")}, QDir::Files)) names.push_back(file.chopped(4));
	// By the names shown ("Phones" before "Phones 2": by the files' names the space came before the dot).
	std::sort(names.begin(), names.end(), [](const QString& a, const QString& b) { return a.compare(b, Qt::CaseInsensitive) < 0; });
	return names;
}

void Playback::chooseEq(const QString& name) {
	std::shared_ptr<EqProfile> profile;
	if (!name.isEmpty()) {
		profile = std::make_shared<EqProfile>();
		std::string why;
		if (!read_eq((eq_dir_ + QLatin1Char('/') + name + QStringLiteral(".txt")).toStdString(), *profile, &why)) {
			// A profile that is gone or holds nothing any more: none, without a word (this also runs at every start).
			profile.reset();
		} else {
			profile->name = name.toStdString();
		}
	}
	eq_ = profile;
	eq_name_ = profile ? name : QString();
	eq_edit_ = profile ? *profile : EqProfile{};
	eq_kept_ = eq_edit_;
	showEqBands();
	session_->set_equaliser(eq_);
	state_dirty_ = true;
	emit eqChanged();
}

// --- Changing the profile in use ---

namespace {

struct KindWord {
	EqBand::Kind kind;
	const char* word;
	bool has_gain;
};
const KindWord kKindWords[] = {{EqBand::Kind::Peak, "bell", true},          {EqBand::Kind::LowShelf, "low shelf", true}, {EqBand::Kind::HighShelf, "high shelf", true},
                               {EqBand::Kind::HighPass, "high-pass", false}, {EqBand::Kind::LowPass, "low-pass", false},  {EqBand::Kind::Notch, "notch", false},
                               {EqBand::Kind::BandPass, "band-pass", false}, {EqBand::Kind::AllPass, "all-pass", false}};
const KindWord& word_of(EqBand::Kind kind) {
	for (const KindWord& k : kKindWords)
		if (k.kind == kind) return k;
	return kKindWords[0];
}
const KindWord& kind_of(const QString& word) {
	for (const KindWord& k : kKindWords)
		if (word == QLatin1String(k.word)) return k;
	return kKindWords[0];
}
// The frequency a filter of this profile would get next: in the widest gap between those there are.
double a_free_place(const EqProfile& profile) {
	std::vector<double> at = {std::log(20.0), std::log(20000.0)};
	for (const EqBand& b : profile.bands) at.push_back(std::log(std::clamp(b.hz, 20.0, 20000.0)));
	std::sort(at.begin(), at.end());
	double best = std::log(1000.0), widest = 0;
	for (size_t i = 0; i + 1 < at.size(); ++i)
		if (at[i + 1] - at[i] > widest) {
			widest = at[i + 1] - at[i];
			best = 0.5 * (at[i] + at[i + 1]);
		}
	const double hz = std::exp(best);
	return hz >= 1000 ? std::round(hz / 100) * 100 : hz >= 100 ? std::round(hz / 10) * 10 : std::round(hz);
}
// Whether two profiles have the same filters.
bool same_filters(const EqProfile& a, const EqProfile& b) {
	if (a.bands.size() != b.bands.size()) return false;
	for (size_t i = 0; i < a.bands.size(); ++i)
		if (a.bands[i].kind != b.bands[i].kind || a.bands[i].hz != b.bands[i].hz || a.bands[i].gain_db != b.bands[i].gain_db || a.bands[i].q != b.bands[i].q) return false;
	return true;
}

}  // namespace

bool Playback::eqUnkept() const { return !eq_name_.isEmpty() && !same_filters(eq_edit_, eq_kept_); }

void Playback::showEqBands() {
	QVector<QVariantList> rows;
	for (const EqBand& b : eq_edit_.bands) rows.push_back({QString::fromLatin1(word_of(b.kind).word), b.hz, b.gain_db, b.q, word_of(b.kind).has_gain});
	eq_bands_.reset(std::move(rows));
	emit eqEdited();
}

double Playback::eqLowered() const {
	// (At the rate the curve is drawn for; at the rate of what plays it can differ by a hair.)
	return eq_edit_.empty() ? 0.0 : -eq_edit_.headroom_db(96000);
}

QVariantList Playback::eqCurve(int points) const {
	QVariantList curve;
	points = std::clamp(points, 2, 2000);
	for (int i = 0; i < points; ++i) curve.push_back(eq_edit_.empty() ? 0.0 : eq_edit_.response_db(20.0 * std::pow(1000.0, (double)i / (points - 1)), 96000));
	return curve;
}

QVariantList Playback::eqCurveOf(const QString& name, int points) const {
	if (name == eq_name_) return eqCurve(points);
	EqProfile profile;
	if (name.isEmpty() || name.contains(QLatin1Char('/')) || name.contains(QLatin1Char('\\')) || !read_eq((eq_dir_ + QLatin1Char('/') + name + QStringLiteral(".txt")).toStdString(), profile, nullptr)) return {};
	QVariantList curve;
	points = std::clamp(points, 2, 2000);
	for (int i = 0; i < points; ++i) curve.push_back(profile.response_db(20.0 * std::pow(1000.0, (double)i / (points - 1)), 96000));
	return curve;
}

QString Playback::nextEqKind(const QString& kind) const {
	static const char* const turn[] = {"bell", "low shelf", "high shelf", "high-pass", "low-pass", "notch"};
	for (size_t i = 0; i < std::size(turn); ++i)
		if (kind == QLatin1String(turn[i])) return QString::fromLatin1(turn[(i + 1) % std::size(turn)]);
	return QStringLiteral("bell");
}

void Playback::setEqBand(int row, const QString& kind, double hz, double gain, double q, bool hear) {
	if (eq_name_.isEmpty() || row < 0 || row >= (int)eq_edit_.bands.size()) return;
	const KindWord& k = kind_of(kind);
	EqBand& band = eq_edit_.bands[(size_t)row];
	band.kind = k.kind;
	band.hz = std::clamp(std::isfinite(hz) ? hz : band.hz, 10.0, 22000.0);
	band.gain_db = k.has_gain ? std::clamp(std::isfinite(gain) ? gain : band.gain_db, -24.0, 24.0) : 0.0;
	band.q = std::clamp(std::isfinite(q) ? q : band.q, 0.1, 20.0);
	eq_bands_.set(row, QStringLiteral("kind"), QString::fromLatin1(k.word));
	eq_bands_.set(row, QStringLiteral("hz"), band.hz);
	eq_bands_.set(row, QStringLiteral("gain"), band.gain_db);
	eq_bands_.set(row, QStringLiteral("q"), band.q);
	eq_bands_.set(row, QStringLiteral("hasGain"), k.has_gain);
	eqDraftChanged();
	emit eqEdited();
	if (hear) hearEq();
}

// By how much a changed profile is played lower is worked out from its curve: the figure the
// file came with belonged to the curve it came with (and is back when the filters are).
void Playback::eqDraftChanged() { eq_edit_.preamp_db = same_filters(eq_edit_, eq_kept_) ? eq_kept_.preamp_db : 0; }

// What plays goes through the profile as it is now. Nothing is written down.
void Playback::hearEq() {
	if (eq_name_.isEmpty() || eq_edit_.empty()) return;
	eqDraftChanged();
	eq_edit_.name = eq_name_.toStdString();
	// What plays is opened anew at its place for a new profile (the gap of a seek): not for a click
	// on a filter's mark without a drag, Enter in a field left as it was, or "Keep" after the change
	// was heard, which change nothing of the sound.
	if (eq_ && eq_->name == eq_edit_.name && same_filters(*eq_, eq_edit_) && eq_->preamp_db == eq_edit_.preamp_db) return;
	eq_ = std::make_shared<EqProfile>(eq_edit_);
	session_->set_equaliser(eq_);
	emit eqEdited();
}

// The profile as it is now, written down in the form it was read in: the listener said "Keep".
void Playback::keepEq() {
	if (eq_name_.isEmpty() || eq_edit_.empty() || !eqUnkept()) return;
	eqDraftChanged();
	eq_edit_.name = eq_name_.toStdString();
	QDir().mkpath(eq_dir_);
	QSaveFile file(eq_dir_ + QLatin1Char('/') + eq_name_ + QStringLiteral(".txt"));
	const std::string text = format_eq(eq_edit_);
	if (!file.open(QIODevice::WriteOnly) || file.write(text.data(), (qint64)text.size()) != (qint64)text.size() || !file.commit()) {
		say(tr("The profile could not be kept in %1").arg(eq_dir_));
		return;
	}
	eq_kept_ = eq_edit_;
	hearEq();
	// The page learns that nothing is left to keep: hearEq() says nothing where the sound stays
	// as it was, which it does at "Keep" after the change was heard. Until 2026-12-14 the page
	// went on showing "Changed" with "Keep" and "As it was", which did nothing by then, and asked
	// about changes not kept when it was left.
	emit eqEdited();
}

// Back to what the profile's file says: the listener said "As it was".
void Playback::revertEq() {
	if (eq_name_.isEmpty() || !eqUnkept()) return;
	eq_edit_ = eq_kept_;
	showEqBands();
	hearEq();
}

void Playback::addEqBand() {
	if (eq_name_.isEmpty() || eq_edit_.bands.size() >= 40) return;
	eq_edit_.bands.push_back({EqBand::Kind::Peak, a_free_place(eq_edit_), 0.0, 1.0});
	showEqBands();
	hearEq();
}

void Playback::removeEqBand(int row) {
	if (eq_name_.isEmpty() || row < 0 || row >= (int)eq_edit_.bands.size() || eq_edit_.bands.size() < 2) return;
	eq_edit_.bands.erase(eq_edit_.bands.begin() + row);
	showEqBands();
	hearEq();
}

bool Playback::newEq(const QString& name) {
	const QString fresh = nameForKeeping(name);
	if (fresh.isEmpty()) return false;
	const QString kept = eq_dir_ + QLatin1Char('/') + fresh + QStringLiteral(".txt");
	if (QFile::exists(kept)) {
		say(tr("There is a profile called \"%1\" already.").arg(fresh));
		return false;
	}
	EqProfile profile;
	profile.bands.push_back({EqBand::Kind::Peak, 1000.0, 0.0, 1.0});
	QDir().mkpath(eq_dir_);
	QSaveFile file(kept);
	const std::string text = format_eq(profile);
	if (!file.open(QIODevice::WriteOnly) || file.write(text.data(), (qint64)text.size()) != (qint64)text.size() || !file.commit()) {
		say(tr("The profile could not be kept in %1").arg(eq_dir_));
		return false;
	}
	chooseEq(fresh);
	return eq_name_ == fresh;
}

bool Playback::copyEq(const QString& name, const QString& to) {
	if (name.isEmpty() || name.contains(QLatin1Char('/'))) return false;
	const QString fresh = nameForKeeping(to);
	if (fresh.isEmpty()) return false;
	const QString kept = eq_dir_ + QLatin1Char('/') + fresh + QStringLiteral(".txt");
	if (QFile::exists(kept)) {
		say(tr("There is a profile called \"%1\" already.").arg(fresh));
		return false;
	}
	if (name == eq_name_ && eqUnkept()) {
		// The profile in use, with changes that are not kept: the copy is what is heard, and
		// the profile itself stays as its file has it.
		EqProfile copy = eq_edit_;
		copy.preamp_db = 0;
		copy.name = fresh.toStdString();
		QSaveFile file(kept);
		const std::string text = format_eq(copy);
		if (!file.open(QIODevice::WriteOnly) || file.write(text.data(), (qint64)text.size()) != (qint64)text.size() || !file.commit()) {
			say(tr("The profile could not be copied."));
			return false;
		}
	} else if (!QFile::copy(eq_dir_ + QLatin1Char('/') + name + QStringLiteral(".txt"), kept)) {
		say(tr("The profile could not be copied."));
		return false;
	}
	chooseEq(fresh);
	return eq_name_ == fresh;
}

namespace {

QByteArray bytes_of(const QString& file) {
	QFile f(file);
	return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}

// Whether a kept correction filter's folder holds the very files given (by content: two files of
// one name were kept under other names).
bool holds_the_same(const QString& folder, const std::vector<std::string>& paths) {
	QList<QByteArray> kept, given;
	for (const QFileInfo& f : QDir(folder).entryInfoList(QDir::Files)) kept.push_back(bytes_of(f.filePath()));
	for (const std::string& p : paths) given.push_back(bytes_of(QString::fromStdString(p)));
	std::sort(kept.begin(), kept.end());
	std::sort(given.begin(), given.end());
	return kept == given;
}

}  // namespace

bool Playback::importEq(const QUrl& file) {
	const QString path = file.isLocalFile() ? file.toLocalFile() : file.toString();
	EqProfile profile;
	std::string why;
	if (!read_eq(path.toStdString(), profile, &why)) {
		say(EngineWords::of(why));
		return false;
	}
	return !keepEqText(text(profile.name), bytes_of(path), profile.passed_over).isEmpty();
}

QString Playback::keepEqText(const QString& given, const QByteArray& bytes, int passed_over) {
	const QString as = keptEqAs(given, bytes);
	if (as.isEmpty()) return {};
	if (passed_over > 0)
		note(tr("%n line(s) of the profile could not be read as filters and are left out.", "", passed_over));
	chooseEq(as);
	return as;
}

QString Playback::keptEqAs(const QString& given, const QByteArray& bytes) {
	// Kept as it was written, under the profile's name (which is no place for a folder's sign).
	QString name = given.trimmed();
	name.replace(QLatin1Char('/'), QLatin1Char('-'));
	name.replace(QLatin1Char('\\'), QLatin1Char('-'));
	if (name.isEmpty() || name.startsWith(QLatin1Char('.'))) name = QStringLiteral("Equaliser");
	QDir().mkpath(eq_dir_);
	// Never in place of a profile that is kept (every AutoEq download is called "ParametricEQ.txt",
	// and one kept may hold the listener's changes): the same content under this name or a numbered
	// one is that profile, other content is kept beside it as "name 2", "name 3" and so on.
	QString as = name;
	for (int n = 2; QFile::exists(eq_dir_ + QLatin1Char('/') + as + QStringLiteral(".txt")); ++n) {
		if (bytes == bytes_of(eq_dir_ + QLatin1Char('/') + as + QStringLiteral(".txt"))) return as;
		as = name + QStringLiteral(" %1").arg(n);
	}
	const QString kept = eq_dir_ + QLatin1Char('/') + as + QStringLiteral(".txt");
	QFile f(kept);
	if (!f.open(QIODevice::WriteOnly | QIODevice::NewOnly) || f.write(bytes) != bytes.size() || !f.flush()) {
		f.remove();
		say(tr("The profile could not be kept in %1").arg(eq_dir_));
		return {};
	}
	f.close();
	QFile::setPermissions(kept, QFile::ReadOwner | QFile::WriteOwner | QFile::ReadGroup | QFile::ReadOther);
	if (as != name) note(tr("A profile called \"%1\" is kept already; this one is kept as \"%2\".").arg(name, as));
	emit eqChanged();
	return as;
}

QString Playback::nameForKeeping(const QString& typed) {
	QString name = typed.trimmed();
	name.replace(QLatin1Char('/'), QLatin1Char('-'));
	if (name.isEmpty() || name.startsWith(QLatin1Char('.'))) {
		say(tr("That is no name to keep it under."));
		return {};
	}
	return name;
}

bool Playback::renameEq(const QString& name, const QString& to) {
	if (name.isEmpty() || name.contains(QLatin1Char('/'))) return false;
	const QString fresh = nameForKeeping(to);
	if (fresh.isEmpty()) return false;
	if (fresh == name) return true;
	const QString from = eq_dir_ + QLatin1Char('/') + name + QStringLiteral(".txt"), kept = eq_dir_ + QLatin1Char('/') + fresh + QStringLiteral(".txt");
	if (QFile::exists(kept)) {
		say(tr("There is a profile called \"%1\" already.").arg(fresh));
		return false;
	}
	if (!QFile::rename(from, kept)) {
		say(tr("The profile could not be given another name."));
		return false;
	}
	// The one in use goes on under its new name (what plays is told the name anew).
	if (name == eq_name_) chooseEq(fresh);
	else emit eqChanged();
	return true;
}

void Playback::removeEq(const QString& name) {
	if (name.isEmpty() || name.contains(QLatin1Char('/'))) return;
	QFile::remove(eq_dir_ + QLatin1Char('/') + name + QStringLiteral(".txt"));
	if (name == eq_name_) chooseEq({});
	else emit eqChanged();
}

QVariantMap Playback::waitingSong() const {
	const QueueItem* q = waitingEntry();
	if (!q || title_.isEmpty()) return {};
	const auto clock = [](double s) { return LibraryStore::timeText(s); };
	const double place = state_.resume_seconds, seconds = q->seconds;
	return QVariantMap{{"waiting", true}, {"trackId", (qint64)q->library_track}, {"title", title_}, {"artist", artist_}, {"album", album_title_},
	                   {"cover", cover_}, {"place", place}, {"seconds", seconds},
	                   {"placeText", seconds > 0 ? tr("%1 of %2").arg(clock(place), clock(seconds)) : clock(place)}};
}

QString Playback::ownVolume() const {
	const double gain = state_.playing ? state_.now.own_gain : 1.0;
	if (gain <= 0.0) return tr("silent (the volume all the way down)");
	const double db = 20.0 * std::log10(gain);
	if (std::abs(db) < 0.005) return QString();
	return tr("volume %1 dB").arg(QLocale().toString(db, 'f', 1));
}

QString Playback::notLevelled() const { return state_.playing ? PathWords::of(state_.now.not_levelled_said) : QString(); }

QString Playback::sourceWords() const { return state_.playing && !source_text_.isEmpty() ? PathWords::file(state_.now.codec, state_.now.source_format) : QString(); }

QStringList Playback::pathStages() const {
	QStringList stages;
	for (const Fact& stage : state_.now.stages_said) stages.push_back(PathWords::of(stage));
	return stages;
}

QStringList Playback::pathKinds() const {
	QStringList kinds;
	for (size_t i = 0; i < state_.now.stages.size(); ++i) kinds.push_back(i < state_.now.stage_kinds.size() ? QString::fromStdString(state_.now.stage_kinds[i]) : QString());
	return kinds;
}

// The way from here to the device, in the window's language.
QString Playback::devicePath() const {
	const SentAway& sent = state_.now.sent;
	if (sent.form == SentAway::Form::None) return state_.now.way.told() ? PathWords::of(state_.now.way) : text(state_.now.device_path);
	const QString rate = QLocale().toString(sent.rate / 1000.0, 'f', sent.rate % 1000 == 0 ? 0 : 1);
	QString what;
	switch (sent.form) {
		case SentAway::Form::Wav: what = tr("WAV, %1 kHz, %2 bits").arg(rate).arg(sent.bits); break;
		case SentAway::Form::EndlessWav: what = tr("WAV without a length, %1 kHz, %2 bits").arg(rate).arg(sent.bits); break;
		case SentAway::Form::Bare: what = tr("bare samples, %1 kHz, %2 bits").arg(rate).arg(sent.bits); break;
		case SentAway::Form::AppleLossless: what = tr("Apple Lossless, %1 kHz, %2 bits").arg(rate).arg(sent.bits); break;
		default: what = tr("DSD%1 as a stream of the kind %2").arg(dsd_multiple(sent.rate)).arg(sent.form == SentAway::Form::Dsf ? QStringLiteral("DSF") : QStringLiteral("DSDIFF"));
	}
	if (!sent.by.empty()) what = QString::fromStdString(sent.by) + QStringLiteral(", ") + what;
	const QString to = QString::fromStdString(sent.to);
	// What is certain first, then, once, what is not.
	if (sent.bits == 0) return tr("the DSD unchanged to %1 over the network (%2); its own program plays it from there, and may make it into PCM, which cannot be seen from here").arg(to, what);
	if (sent.untouched) return tr("every sample unchanged to %1 over the network (%2); its own program plays it from there, and may change the rate or the level, which cannot be seen from here").arg(to, what);
	if (sent.as_it_is) return tr("as it comes from here to %1 over the network (%2); its own program plays it from there, and may change the rate or the level, which cannot be seen from here").arg(to, what);
	return tr("to %1 over the network (%2, with dither); its own program plays it from there, and may change the rate or the level, which cannot be seen from here").arg(to, what);
}

QString Playback::pathWords() const {
	QStringList parts = pathStages();
	// (Elsewhere it is part of the way from here on.)
	if (state_.now.sent.form != SentAway::Form::None && !ownVolume().isEmpty()) parts << ownVolume();
	if (!notLevelled().isEmpty()) parts << tr("not levelled: %1").arg(notLevelled());
	if (!devicePath().isEmpty()) parts << devicePath();
	return parts.join(QStringLiteral("; "));
}

// From what the engine knows of the way, never from its words.
QString Playback::pathShort() const {
	const NowPlaying& now = state_.now;
	if (!state_.playing || now.output_path.empty()) return {};
	if (now.exact) return tr("bit-perfect");
	if (now.changes > 0) return tr("%n change(s)", "", (int)now.changes);
	// Nothing is known to change them: checked to the device (audio out of a lossy file has no samples of its own
	// to keep), or there is something on the way nobody can look into (a player on the network, Windows' mixer).
	return now.checked ? tr("unprocessed") : tr("sent unchanged");
}

QString Playback::exactWhy() const {
	if (!state_.playing) return {};
	QString why = exactReason();
	if (!notLevelled().isEmpty())
		why += QLatin1Char(' ') + tr("\u201cEverything equally loud\u201d leaves this track at its own level: %1.").arg(notLevelled());
	return why;
}

QString Playback::exactReason() const {
	const NowPlaying& now = state_.now;
	if (now.exact) {
		if (now.source_format.kind == SampleKind::Coded)
			return now.source_format.objects ? tr("Lit: the receiver gets the file's own stream, undecoded, and decodes it itself, %1 included.").arg(QString::fromLatin1(objects_name(now.source_format.coding)))
			                                 : tr("Lit: the receiver gets the file's own stream, undecoded, and decodes it itself.");
		return now.source_format.kind == SampleKind::DSD ? tr("Lit: the device gets the file's own bits. Nothing changes them on the way.")
		                                                 : tr("Lit: the device gets the file's own samples. Nothing changes them on the way.");
	}
	const QString rule = tr("The bars are lit when the device gets exactly what is in the file.") + QLatin1Char(' ');
	if (!now.stages.empty()) {
		// Lowered for its peaks alone: nothing is switched on for that.
		if (now.stages.size() == 1 && now.level_for_peaks) {
			return rule + tr("Not here: Arietta plays this track %1 dB lower, so that peaks above full scale, which loud music has in files like this one (MP3, AAC, Opus), are not cut off.")
			                  .arg(QLocale().toString(std::abs(now.level_db), 'f', 1));
		}
		// The one thing most often switched on, in the words the settings have for it.
		if (now.stages.size() == 1 && !now.level.empty() && now.level_db != 0) {
			return rule + (now.level_db < 0 ? tr("Not here: \u201ceverything equally loud\u201d is switched on under Settings, and it plays this track %1 dB lower.")
			                                : tr("Not here: \u201ceverything equally loud\u201d is switched on under Settings, and it plays this track %1 dB higher."))
			                  .arg(QLocale().toString(std::abs(now.level_db), 'f', 1));
		}
		// What is switched on, or what the device made necessary (a rate it does not take): the steps say which.
		return rule + tr("Not here: Arietta changes the sound on its way (%1).").arg(pathStages().join(QStringLiteral("; ")));
	}
	if (now.source_format.kind == SampleKind::PCM && now.source_format.pcm == PcmFormat::F32) {
		return rule + tr("A file like this one has no such samples: they are worked out while it plays (as for every MP3, AAC or Opus file) "
		                 "and rounded for the device. Nothing else is done to them.");
	}
	// To a player elsewhere on the network nothing can be checked beyond this computer, and the step above says so.
	if (now.sent.form != SentAway::Form::None)
		return rule + (now.changes == 0 ? tr("The player is sent exactly that. What it hands to its loudspeakers only the player knows, so they are not lit.")
		                                : tr("Not here: the last step says what Arietta does to the sound for this player."));
	return rule + tr("Not here, because of what happens behind Arietta: %1.").arg(devicePath());
}

int Playback::crossfeed() const {
	return !crossfeed_.on() ? 0 : crossfeed_.name == "light" ? 1 : crossfeed_.name == "strong" ? 3 : 2;
}

void Playback::setCrossfeed(int strength) {
	crossfeed_ = strength == 1 ? crossfeed_preset("light") : strength == 2 ? crossfeed_preset("medium") : strength == 3 ? crossfeed_preset("strong") : CrossfeedSetting{};
	session_->set_crossfeed(crossfeed_);
	state_dirty_ = true;
	emit progressChanged();
}

void Playback::setMono(bool on) {
	if (on == mono()) return;
	mix_levels_.mono = on;
	session_->set_downmix_levels(mix_levels_);
	state_dirty_ = true;
	emit progressChanged();
}

void Playback::setMixLevels(double centre, double surrounds, bool lfe) {
	// The levels offered; anything else (a state file written by hand) is the usual level.
	MixLevels m;
	if (centre == -4.5 || centre == -6) m.centre_db = centre;
	if (surrounds == -6 || surrounds <= -90) m.surround_db = surrounds <= -90 ? -100 : surrounds;
	m.lfe = lfe;
	m.mono = mono();
	if (m == mix_levels_) return;
	mix_levels_ = m;
	session_->set_downmix_levels(m);
	state_dirty_ = true;
	emit progressChanged();
}

void Playback::setDsdToPcm(int filter, bool up) {
	DsdConversion c;
	c.filter = filter == 1 ? DsdFilter::Steep : filter == 2 ? DsdFilter::Wide : DsdFilter::Standard;
	c.gain_db = up ? kDsdReferenceGainDb : 0;
	if (c == dsd_to_pcm_) return;
	dsd_to_pcm_ = c;
	session_->set_dsd_to_pcm(c);
	state_dirty_ = true;
	emit progressChanged();
}

void Playback::setToDsd(int multiple) {
	to_dsd_ = multiple == 64 || multiple == 128 || multiple == 256 || multiple == 512 ? multiple : 0;
	session_->set_dsd_output((uint32_t)to_dsd_ * 44100, (unsigned)modulator_);
	state_dirty_ = true;
	emit progressChanged();
}

void Playback::setDsdStays(bool on) {
	dsd_stays_ = on;
	session_->set_dsd_stays(on);
	state_dirty_ = true;
	emit progressChanged();
}

QString Playback::toDsdNow() const {
	if (to_dsd_ == 0 || !state_.playing) return {};
	const NowPlaying& now = state_.now;
	if (std::find(now.stage_kinds.begin(), now.stage_kinds.end(), "to-dsd") != now.stage_kinds.end()) return tr("What plays now is made into DSD%1.").arg(to_dsd_);
	if (now.source_format.kind == SampleKind::DSD && now.stages.empty())
		return tr("What plays now is DSD%1 already: it goes out as it is, bit for bit, and this setting leaves it alone.").arg(dsd_multiple(now.source_format.rate));
	if (state_.volume_db < 0.0) return tr("What plays now goes out as PCM, because the volume is turned down: DSD has no volume. At full volume it is DSD again.");
	return tr("What plays now goes out as PCM: the output did not take DSD%1.").arg(to_dsd_);
}

QVariantMap Playback::soundNow() const {
	QVariantMap said;
	if (!state_.playing) return said;
	const NowPlaying& now = state_.now;
	if (state_.level != LevelMode::Off && !now.not_levelled.empty()) {
		const Phrase why = now.not_levelled_said.phrase;
		said[QStringLiteral("level")] =
		    live_ ? tr("What plays now is a station: its loudness cannot be measured before it is heard, so it plays at its own level.")
		    : why == Phrase::NotMeasuredDisc ? tr("What plays now is a disc in the drive, which is not measured: it plays at its own level.")
		    : why == Phrase::DsdAsDsd ? tr("What plays now is DSD that goes out as it is: it plays at its own level, untouched.")
		                                   : tr("What plays now has not been measured yet, so it plays at its own level (“Measure now” measures it).");
	}
	if (live_ && speedOf(false).on()) said[QStringLiteral("speed")] = tr("What plays now is a station, heard as it comes: at its own speed and pitch.");
	if (live_ && state_.crossfade.seconds > 0)
		said[QStringLiteral("crossfade")] = tr("What plays now is a station: it has no end to fade into the next.");
	if (setting(QStringLiteral("noiseShaping"), true).toBool())
		said[QStringLiteral("noiseShaping")] =
		    now.shaped ? tr("At work on what plays now.")
		               : tr("Not at work on what plays now: nothing brings it down to 16 bits or fewer at 44.1 or 48 kHz. That happens only on the way to a device that takes no more than 16 bits, never through the sound system.");
	return said;
}

QStringList Playback::corrections() const {
	return QDir(correction_dir_).entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name | QDir::IgnoreCase);
}

void Playback::chooseCorrection(const QString& name) {
	std::shared_ptr<Correction> correction;
	if (!name.isEmpty() && !name.contains(QLatin1Char('/'))) {
		correction = std::make_shared<Correction>();
		correction->name = name.toStdString();
		// One that is gone or holds no filter any more: none, without a word (this also runs at every start).
		if (!read_correction(correction_files_in((correction_dir_ + QLatin1Char('/') + name).toStdString()), *correction)) correction.reset();
	}
	correction_ = correction;
	correction_name_ = correction ? name : QString();
	session_->set_correction(correction_);
	state_dirty_ = true;
	emit correctionChanged();
}

bool Playback::importCorrection(const QList<QUrl>& files) {
	std::vector<std::string> paths;
	for (const QUrl& file : files) paths.push_back((file.isLocalFile() ? file.toLocalFile() : file.toString()).toStdString());
	Correction read;
	std::string why;
	if (!read_correction(paths, read, &why)) {
		say(EngineWords::of(why));
		return false;
	}
	// Kept as the files it came as, in a folder under its name (which is no place for a folder's sign).
	QString name = text(read.name).trimmed();
	name.replace(QLatin1Char('/'), QLatin1Char('-'));
	if (name.isEmpty() || name.startsWith(QLatin1Char('.'))) name = QStringLiteral("Correction");
	// Never in place of a filter that is kept: the same files under this name or a numbered one are
	// that filter, others are kept beside it as "name 2" and so on.
	QString as = name;
	for (int n = 2; QFileInfo::exists(correction_dir_ + QLatin1Char('/') + as); ++n) {
		if (holds_the_same(correction_dir_ + QLatin1Char('/') + as, paths)) {
			chooseCorrection(as);
			return !correction_name_.isEmpty();
		}
		as = name + QStringLiteral(" %1").arg(n);
	}
	const QString kept = correction_dir_ + QLatin1Char('/') + as;
	if (!QDir().mkpath(kept)) {
		say(tr("The filter could not be kept in %1").arg(correction_dir_));
		return false;
	}
	int number = 0;
	for (const std::string& path : paths) {
		const QFileInfo from(text(path));
		// Two files of the same name from two folders: both are kept.
		QString file_as = from.fileName();
		while (QFile::exists(kept + QLatin1Char('/') + file_as)) file_as = from.completeBaseName() + QStringLiteral(" %1.").arg(++number) + from.suffix();
		if (!QFile::copy(from.filePath(), kept + QLatin1Char('/') + file_as)) {
			say(tr("The filter could not be kept in %1").arg(correction_dir_));
			QDir(kept).removeRecursively();
			return false;
		}
		QFile::setPermissions(kept + QLatin1Char('/') + file_as, QFile::ReadOwner | QFile::WriteOwner | QFile::ReadGroup | QFile::ReadOther);
	}
	if (as != name) note(tr("A filter called \"%1\" is kept already; this one is kept as \"%2\".").arg(name, as));
	chooseCorrection(as);
	return !correction_name_.isEmpty();
}

bool Playback::renameCorrection(const QString& name, const QString& to) {
	if (name.isEmpty() || name.contains(QLatin1Char('/')) || name.startsWith(QLatin1Char('.'))) return false;
	const QString fresh = nameForKeeping(to);
	if (fresh.isEmpty()) return false;
	if (fresh == name) return true;
	if (QFileInfo::exists(correction_dir_ + QLatin1Char('/') + fresh)) {
		say(tr("There is a filter called \"%1\" already.").arg(fresh));
		return false;
	}
	if (!QDir(correction_dir_).rename(name, fresh)) {
		say(tr("The filter could not be given another name."));
		return false;
	}
	if (name == correction_name_) chooseCorrection(fresh);
	else emit correctionChanged();
	return true;
}

void Playback::removeCorrection(const QString& name) {
	if (name.isEmpty() || name.contains(QLatin1Char('/')) || name.startsWith(QLatin1Char('.'))) return;
	QDir(correction_dir_ + QLatin1Char('/') + name).removeRecursively();
	if (name == correction_name_) chooseCorrection({});
	else emit correctionChanged();
}

void Playback::setRepeat(int repeat) { session_->set_repeat(repeat == 2 ? Player::Repeat::One : repeat == 1 ? Player::Repeat::All : Player::Repeat::Off); }

// The queue and the place in it, the volume and the repeat setting, as a small JSON file.
bool Playback::saveState() {
	if (state_file_.isEmpty() || keep_nothing_) return false;
	noteDopDevice();
	state_dirty_ = false;
	QDir().mkpath(QFileInfo(state_file_).absolutePath());
	// The queue has a file of its own beside this one, written when it is another queue: it
	// may be a whole library, and this file is written three times a minute while music plays
	// (where the music is at). A hundred thousand entries are 25 MiB of text.
	// It is made and written by a thread of its own (half a second for that many in the window's
	// thread); quick changes in a row are written once, the newest.
	if (state_.queue_version != queue_handed_ || queue_unwritten_.exchange(false)) {
		queue_handed_ = state_.queue_version;
		bool start = false;
		{
			std::lock_guard lock(queue_file_m_);
			start = !queue_to_write_;
			queue_to_write_ = state_.queue;
		}
		if (start) queue_pool_.start([this] { writeQueueFile(); });
	}
	const int at = state_.place;
	per_output_[outputKey(output_)] = settingsOfOutput();
	const QJsonObject output = output_.given ? kept_output_ : QJsonObject{{"kind", output_.kind}, {"id", output_.id}, {"name", output_.name}, {"dop", output_.dop}, {"dopFor", output_.dop_for}, {"dopName", output_.dop_name}, {"cardVolume", output_.card_volume}, {"delay", output_.delay}, {"sentAtMost", output_.at_most}, {"tracksSent", output_.tracks}, {"player", kept_of(output_.memory)}};
	QJsonObject all{{"version", 1},
	                      {"index", at},
	                      {"position", state_.place_seconds},
	                      {"volumeDb", state_.volume_db},
	                      {"repeat", (int)state_.repeat},
	                      {"shuffle", (int)state_.shuffle_mode},
	                      {"loudness", (int)state_.level},
	                      {"measuring", library_->measuring() && !library_->measurementStopped()},
	                      {"measurementStopped", library_->measurementStopped()},
	                      {"loudnessTarget", state_.level_target},
	                      {"deemphasis", state_.deemphasis},
	                      {"crossfade", QJsonObject{{"seconds", state_.crossfade.seconds}, {"withinAlbums", state_.crossfade.within_albums}}},
	                      {"speed", QJsonObject{{"speed", state_.speed.speed}, {"pitch", state_.speed.semitones}, {"back", QJsonArray{speed_back_.speed, speed_back_.semitones}},
	                                            {"talk", QJsonArray{state_.talk_speed.speed, state_.talk_speed.semitones}}, {"talkBack", QJsonArray{talk_back_.speed, talk_back_.semitones}}}},
	                      {"outputs", per_output_},
	                      {"presets", presets_},
	                      {"settings", settings_},
	                      {"players", players_},
	                      {"output", output}};
	// What was heard of the entry that goes on at the next start: one hearing, one play at most.
	if (heard_at_end_.entry != 0) all["hearing"] = QJsonObject{{"seconds", heard_at_end_.seconds}, {"counted", heard_at_end_.counted}};
	QSaveFile file(state_file_);
	if (!file.open(QIODevice::WriteOnly)) return false;
	// For the listener's eyes only: it may hold a token of theirs (listenbrainz.h).
	file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
	const auto data = QJsonDocument(all).toJson(QJsonDocument::Compact);
	return file.write(data) == data.size() && file.commit();
}

bool Playback::saveForBackup() {
	if (!saveState()) return false;
	waitForQueueFile();
	return !queue_unwritten_;
}

QString Playback::queueFile() const { return state_file_ + QStringLiteral(".queue"); }

void Playback::writeQueueFile() {
	std::vector<QueueItem> items;
	{
		std::lock_guard lock(queue_file_m_);
		if (!queue_to_write_) return;
		items = std::move(*queue_to_write_);
		queue_to_write_.reset();
	}
	QJsonArray entries;
	for (const QueueItem& q : items) {
		entries.append(QJsonObject{{"path", text(q.ref.path)},  {"subtrack", q.ref.subtrack},    {"multichannel", q.ref.area == TrackRef::Area::Multichannel},
		                           {"from", q.ref.from},        {"to", q.ref.to},
		                           {"track", (qint64)q.library_track}, {"title", text(q.title)}, {"artist", text(q.artist)},
		                           {"album", text(q.album)},    {"seconds", q.seconds}});
		if (!q.ref.sheet.empty()) {
			QJsonObject entry = entries.last().toObject();
			entry.insert("sheet", text(q.ref.sheet));
			entries.replace(entries.size() - 1, entry);
		}
	}
	QSaveFile queue(queueFile());
	if (!queue.open(QIODevice::WriteOnly)) {
		queue_unwritten_ = true;
		return;
	}
	// The listener's alone, as the state file is: it names what was queued, and stations' addresses.
	queue.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
	if (!(queue.write(QJsonDocument(entries).toJson(QJsonDocument::Compact)) >= 0 && queue.commit())) queue_unwritten_ = true;
}

void Playback::restoreState() {
	if (state_file_.isEmpty()) return;
	QFile file(state_file_);
	if (!file.open(QIODevice::ReadOnly)) return;
	const QByteArray bytes = file.readAll();
	file.close();
	QJsonParseError fault;
	const QJsonDocument read = QJsonDocument::fromJson(bytes, &fault);
	const QJsonObject all = read.object();
	if (all.value("version").toInt() != 1) {
		// Cut short, edited by hand, or written by a later Arietta: set aside as it is, with the queue
		// beside it, and never written over (it holds tokens, phones let in, every output's settings).
		if (bytes.trimmed().isEmpty()) return;
		const QString aside = state_file_ + QStringLiteral(".unread");
		QFile::remove(aside);
		const bool moved = QFile::rename(state_file_, aside);
		if (QFile::exists(queueFile())) {
			QFile::remove(queueFile() + QStringLiteral(".unread"));
			QFile::rename(queueFile(), queueFile() + QStringLiteral(".unread"));
		}
		const bool later = read.isObject() && all.value("version").toInt() > 1;
		keep_nothing_ = !moved;
		if (!moved) say(tr("The settings kept at %1 could not be read, nor set aside; Arietta starts with its own and keeps nothing until it is started again.").arg(state_file_));
		else if (later) say(tr("The settings kept at %1 were written by a later Arietta and could not be read. They were set aside as %2; Arietta starts with its own.").arg(state_file_, aside));
		else say(tr("The settings kept at %1 could not be read. They were set aside as %2; Arietta starts with its own.").arg(state_file_, aside));
		return;
	}
	// The queue: in its own file, or (a state file from before it had one) in this one.
	QJsonArray entries = all.value("queue").toArray();
	if (!all.contains("queue")) {
		QFile queue(queueFile());
		if (queue.open(QIODevice::ReadOnly)) entries = QJsonDocument::fromJson(queue.readAll()).array();
	}
	std::vector<QueueItem> items;
	items.reserve((size_t)entries.size());
	// What the library knows about a track's loudness and album is not written down with the
	// queue: it is asked anew, for all of them in one go.
	std::unordered_map<int64_t, QueueItem> known_tracks;
	{
		QList<qint64> ids;
		for (const QJsonValue& value : entries)
			if (const qint64 id = value.toObject().value("track").toInteger(); id != 0) ids.push_back(id);
		for (QueueItem& known : library_->trackItems(ids)) {
			const int64_t id = known.library_track;
			known_tracks.emplace(id, std::move(known));
		}
	}
	for (const QJsonValue& value : entries) {
		const QJsonObject o = value.toObject();
		QueueItem q;
		q.ref.path = o.value("path").toString().toStdString();
		q.ref.subtrack = o.value("subtrack").toInt(-1);
		q.ref.area = o.value("multichannel").toBool() ? TrackRef::Area::Multichannel : TrackRef::Area::Stereo;
		q.ref.from = o.value("from").toDouble();
		q.ref.to = o.value("to").toDouble();
		q.ref.sheet = o.value("sheet").toString().toStdString();
		q.title = o.value("title").toString().toStdString();
		q.artist = o.value("artist").toString().toStdString();
		q.album = o.value("album").toString().toStdString();
		q.seconds = o.value("seconds").toDouble();
		if (const qint64 id = o.value("track").toInteger(); id != 0) {
			// The number alone does not say which recording it is: a library begun anew counts from one
			// again. It is the entry's where the library has it at the entry's own place, and else what
			// the library has there.
			const auto known = known_tracks.find(id);
			QueueItem there;
			if (known != known_tracks.end() && same_place(known->second.ref, q.ref)) there = known->second;
			else if (const auto found = library_->trackItems({library_->trackAt(q.ref)}); !found.empty()) there = found.front();
			q.library_track = there.library_track;
			q.loudness = there.loudness;
			q.group = there.group;
		}
		if (!q.ref.path.empty()) items.push_back(std::move(q));
	}
	settings_ = all.value("settings").toObject();
	set_noise_shaping(settings_.value("noiseShaping").toBool(true));
	const double volume = all.value("volumeDb").toDouble(0.0);
	if (volume < 0.0) session_->set_volume_db(volume);
	setRepeat(all.value("repeat").toInt());
	setLevelTarget(all.value("loudnessTarget").toDouble(kReferenceLufs));
	setDeemphasis(all.value("deemphasis").toBool(true));
	if (const QJsonObject fade = all.value("crossfade").toObject(); !fade.isEmpty()) setCrossfade(fade.value("seconds").toDouble(), fade.value("withinAlbums").toBool());
	if (const QJsonObject speed = all.value("speed").toObject(); !speed.isEmpty()) {
		const QJsonArray back = speed.value("back").toArray();
		speed_back_ = SpeedSetting{back.at(0).toDouble(1.0), back.at(1).toDouble(0.0)}.held();
		changeSpeed(SpeedSetting{speed.value("speed").toDouble(1.0), speed.value("pitch").toDouble(0.0)}, false);
		const QJsonArray talk = speed.value("talk").toArray(), talk_back = speed.value("talkBack").toArray();
		talk_back_ = SpeedSetting{talk_back.at(0).toDouble(1.0), talk_back.at(1).toDouble(0.0)}.held();
		changeSpeed(SpeedSetting{talk.at(0).toDouble(1.0), talk.at(1).toDouble(0.0)}, false, true);
	}
	if (all.value("measurementStopped").toBool()) library_->stopMeasuring();
	setLevelMode(all.value("loudness").toInt());
	if (all.value("measuring").toBool() && !library_->measurementStopped()) library_->measureLoudness();
	// What the output in use was set to. (A file from before each output had its own names the
	// four settings once, for all outputs: they go to the output that is in use.)
	per_output_ = all.value("outputs").toObject();
	presets_ = all.value("presets").toArray();
	// What was set for an output that is known under another id now goes along with it.
	if (!kept_output_id_.isEmpty() && kept_output_id_ != output_.id) {
		const QString before = output_.kind + QLatin1Char(':') + kept_output_id_;
		if (per_output_.contains(before) && !per_output_.contains(outputKey(output_))) per_output_[outputKey(output_)] = per_output_.value(before);
		state_dirty_ = true;
	}
	players_ = all.value("players").toArray();
	takeSettingsOfOutput(per_output_.contains(outputKey(output_)) ? per_output_.value(outputKey(output_)).toObject() : all);
	// (Shuffled as it was: the queue's file holds the order the listener had.)
	const int shuffle = all.value("shuffle").toInt();
	Hearing heard;
	if (const QJsonObject hearing = all.value("hearing").toObject(); !hearing.isEmpty())
		heard = {1, std::max(0.0, hearing.value("seconds").toDouble()), hearing.value("counted").toBool()};
	if (!items.empty())
		session_->restore(std::move(items), (size_t)std::max(0, all.value("index").toInt()), all.value("position").toDouble(),
		                  shuffle == 2 ? Shuffle::Albums : shuffle == 1 ? Shuffle::Tracks : Shuffle::Off, heard);
	wake();
}

void Playback::next() { session_->next(); }
void Playback::previous() { session_->previous(); }
void Playback::seek(double seconds) {
	if (!session_ || live_) return;               // a station cannot be jumped in
	session_->seek_to(seconds);
	seek_target_ = std::max(0.0, seconds);
	seek_entry_ = shown_entry_;
	seek_clock_.start();
	since_position_.restart();
	emit progressChanged();
}
void Playback::setVolumeDb(double db) { session_->set_volume_db(db <= -60.0 ? -100.0 : std::min(db, 0.0)); }

void Playback::cycleRepeat(bool said) {
	const auto now = state_.repeat;
	const auto to = now == Player::Repeat::Off ? Player::Repeat::All : now == Player::Repeat::All ? Player::Repeat::One : Player::Repeat::Off;
	session_->set_repeat(to);
	if (said) note(to == Player::Repeat::All ? tr("Now: repeat queue.") : to == Player::Repeat::One ? tr("Now: repeat track.") : tr("Now: no repeating."));
}

void Playback::toggleMute() {
	if (!session_) return;
	if (volumeDb() > -100.0) {
		unmuted_db_ = volumeDb();
		setVolumeDb(-100.0);
		note(tr("Silent. Ctrl+Shift+Down again brings the sound back."));
	} else if (unmuted_db_ <= 0) {
		setVolumeDb(unmuted_db_);
		unmuted_db_ = 1;
	} else {
		// Turned all the way down by hand: there is no level to go back to, and full volume
		// all at once could be far too loud.
		note(tr("The volume was turned all the way down; Ctrl+Up turns it up step by step."));
	}
}

void Playback::rateWhatPlays(int marks) {
	if (track_id_ <= 0 || !library_ || !library_->holds(track_id_)) {      // (its folder may have been taken out since)
		note(tr("Only a track of the library can be rated."));
		return;
	}
	marks = std::clamp(marks, 0, 5);
	library_->rate(track_id_, marks * 2);
	note(marks > 0 ? tr("\u201c%1\u201d: %n mark(s).", "", marks).arg(title_) : tr("\u201c%1\u201d: no rating.").arg(title_));
}

void Playback::toggleShuffle() { session_->set_shuffle(!state_.shuffle); }
void Playback::setShuffleMode(int mode) {
	if (!session_) return;
	session_->set_shuffle_mode(mode == 1 ? Shuffle::Tracks : mode == 2 ? Shuffle::Albums : Shuffle::Off);
}

void Playback::stepVolume(int direction) {
	const double now = volumeDb();
	if (direction > 0) setVolumeDb(std::min(0.0, std::max(-60.0, now) + 3));      // (-60 and below is silence)
	else if (direction < 0) setVolumeDb(now - 3 < -60 ? -100.0 : now - 3);
}
void Playback::cycleShuffle(bool said) {
	const Shuffle to = state_.shuffle_mode == Shuffle::Off ? Shuffle::Tracks : state_.shuffle_mode == Shuffle::Tracks ? Shuffle::Albums : Shuffle::Off;
	session_->set_shuffle_mode(to);
	if (said) note(to == Shuffle::Tracks ? tr("Now: shuffle tracks.") : to == Shuffle::Albums ? tr("Now: shuffle albums.") : tr("Now: no shuffling."));
	// Shuffling orders the queue, and by albums it has nothing to order where the queue is one
	// album: said, with where to get more of them, since nothing else shows that nothing happened.
	if (to == Shuffle::Albums && !state_.queue.empty()) {
		const auto group_of = [](const QueueItem& q) { return !q.group.empty() ? q.group : q.ref.path.substr(0, q.ref.path.rfind('/') == std::string::npos ? 0 : q.ref.path.rfind('/')); };
		const std::string first = group_of(state_.queue[0]);
		if (std::all_of(state_.queue.begin(), state_.queue.end(), [&](const QueueItem& q) { return group_of(q) == first; }))
			note(tr("The queue holds one album, so there are no albums to shuffle: it plays in its order. “Albums at random” on the albums page plays all of them that way."));
	}
}
void Playback::toggleStopAfter() { session_->set_stop_after(!state_.stop_after); }
