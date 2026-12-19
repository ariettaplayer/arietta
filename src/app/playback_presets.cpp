// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/playback.h"

#include <QDateTime>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocale>
#include <QSaveFile>

#include <cmath>

#include "engine/device_caps.h"
#include "engine/eq.h"
#include "engine/loudness.h"

using namespace arietta;

// Presets: named sets of the output's sound settings (see `presets` in playback.h), and what
// interrupted the sound on the output in use.

namespace {

// What of an output's settings a preset is, in this order (the order its changes are said in).
const char* const kPresetKeys[] = {"loudness", "loudnessTarget", "equaliser", "correction", "crossfeed", "mix", "dsdFilter", "dsdUp", "filter",
                                   "upsampling", "upsampleTo", "toDsd", "modulator", "dsdStays"};

QJsonObject preset_part(const QJsonObject& settings) {
	QJsonObject part;
	for (const char* key : kPresetKeys)
		if (settings.contains(QLatin1String(key))) part.insert(QLatin1String(key), settings.value(QLatin1String(key)));
	return part;
}

// Equal as settings: a number read back from a file is a double where it was an int.
bool same(const QJsonValue& a, const QJsonValue& b) {
	if (a.isDouble() && b.isDouble()) return a.toDouble() == b.toDouble();
	if (a.isObject() && b.isObject()) {
		const QJsonObject x = a.toObject(), y = b.toObject();
		if (x.keys() != y.keys()) return false;
		for (auto i = x.begin(); i != x.end(); ++i)
			if (!same(i.value(), y.value(i.key()))) return false;
		return true;
	}
	return a == b;
}

// Only what a preset may hold, of the kind each holds: what comes from a file is anybody's.
QJsonObject checked_part(const QJsonObject& given) {
	QJsonObject part;
	const int mode = given.value("loudness").toInt(-1);
	if (mode >= 0 && mode <= 3) part["loudness"] = mode;
	const double target = given.value("loudnessTarget").toDouble();
	if (target == -23 || target == kReferenceLufs || target == -14) part["loudnessTarget"] = target;
	for (const char* k : {"equaliser", "correction", "dsdFilter", "upsampleTo"})
		if (given.value(QLatin1String(k)).isString()) part.insert(QLatin1String(k), given.value(QLatin1String(k)).toString().left(200));
	for (const char* k : {"crossfeed", "filter", "toDsd", "modulator"})
		if (given.value(QLatin1String(k)).isDouble()) part.insert(QLatin1String(k), (int)std::clamp(given.value(QLatin1String(k)).toDouble(), -1.0, 4096.0));
	for (const char* k : {"dsdUp", "upsampling", "dsdStays"})
		if (given.value(QLatin1String(k)).isBool()) part.insert(QLatin1String(k), given.value(QLatin1String(k)).toBool());
	const QJsonObject mix = given.value(QLatin1String("mix")).toObject();
	if (mix.value("centre").isDouble() && mix.value("surrounds").isDouble() && mix.value("lfe").isBool())
		part.insert(QStringLiteral("mix"), QJsonObject{{"centre", std::clamp(mix.value("centre").toDouble(), -100.0, 0.0)},
		                                               {"surrounds", std::clamp(mix.value("surrounds").toDouble(), -100.0, 0.0)},
		                                               {"lfe", mix.value("lfe").toBool()}});
	return part;
}

QString kept_name(const QString& typed) {
	QString name = typed.simplified().left(100);
	return name;
}

}  // namespace

// ReplayGain follows listening across devices. Only an explicit preset choice changes it.
QJsonObject Playback::currentPreset() const {
	QJsonObject part = preset_part(settingsOfOutput());
	part["loudness"] = levelMode();
	part["loudnessTarget"] = levelTarget();
	return part;
}

QJsonObject Playback::presetOf(const QString& name) const {
	for (const QJsonValue& p : presets_)
		if (p.toObject().value("name").toString() == name) return p.toObject();
	return {};
}

// A setting's value in words, as Settings names it.
static QString value_words(const QString& key, const QJsonValue& v) {
	const auto on_off = [](bool on) { return on ? Playback::tr("on") : Playback::tr("off"); };
	if (key == "loudness") {
		const QStringList modes = {Playback::tr("off"), Playback::tr("by tracks"), Playback::tr("by albums"), Playback::tr("automatic")};
		return modes.value(v.toInt(), modes[0]);
	}
	if (key == "loudnessTarget") return QStringLiteral("%1 LUFS").arg(v.toInt());
	if (key == "equaliser" || key == "correction") return v.toString().isEmpty() ? Playback::tr("off") : QStringLiteral("“%1”").arg(v.toString());
	if (key == "crossfeed") {
		const QStringList words = {Playback::tr("off"), Playback::tr("light"), Playback::tr("medium"), Playback::tr("strong")};
		return words.value(v.toInt(), words[0]);
	}
	if (key == "mix") {
		const QJsonObject m = v.toObject();
		const double surrounds = m.value("surrounds").toDouble(-3);
		return Playback::tr("centre %1 dB, surrounds %2, bass %3")
		    .arg(QLocale().toString(m.value("centre").toDouble(-3), 'f', 1),
		         surrounds <= -100 ? Playback::tr("left out") : Playback::tr("%1 dB").arg(QLocale().toString(surrounds, 'f', 1)),
		         m.value("lfe").toBool() ? Playback::tr("mixed in") : Playback::tr("left out"));
	}
	if (key == "dsdFilter") {
		const QString f = v.toString();
		return f == "steep" ? Playback::tr("steep") : f == "wide" ? Playback::tr("wide") : Playback::tr("standard");
	}
	if (key == "dsdUp") return v.toBool() ? QStringLiteral("+6 dB") : QStringLiteral("0 dB");
	if (key == "filter") {
		const QStringList words = {Playback::tr("sharp"), Playback::tr("sharp, ringing behind"), Playback::tr("gentle"), Playback::tr("gentle, ringing behind"),
		                           Playback::tr("sharp, little ringing before"), Playback::tr("apodizing")};
		return words.value(v.toInt(), words[0]);
	}
	if (key == "upsampleTo") {
		UpsampleTo to;
		if (!parse_upsample_to(v.toString().toStdString(), to)) to = UpsampleTo{};
		const auto khz = [](uint32_t hz) { return QLocale().toString(hz / 1000.0, 'f', hz % 1000 ? 1 : 0); };
		if (to.exactly_hz) return Playback::tr("%1 kHz for everything").arg(khz(to.exactly_hz));
		QStringList parts;
		if (to.times) parts << Playback::tr("at most %1 times the file's rate").arg(to.times);
		if (to.highest_hz) parts << Playback::tr("up to %1 kHz").arg(khz(to.highest_hz));
		if (parts.isEmpty()) parts << Playback::tr("as high as it goes");
		if (to.any_rate) parts << Playback::tr("by any ratio");
		return parts.join(QStringLiteral(", "));
	}
	if (key == "toDsd") return v.toInt() > 0 ? QStringLiteral("DSD%1").arg(v.toInt()) : Playback::tr("off");
	if (key == "modulator") return v.toInt() == 7 ? Playback::tr("order 7") : v.toInt() == 5 ? Playback::tr("order 5") : Playback::tr("looks ahead");
	return on_off(v.toBool());
}

static QString key_words(const QString& key) {
	if (key == "loudness") return QStringLiteral("ReplayGain");
	if (key == "loudnessTarget") return Playback::tr("ReplayGain target");
	if (key == "equaliser") return Playback::tr("Equaliser");
	if (key == "correction") return Playback::tr("Correction filter");
	if (key == "crossfeed") return Playback::tr("Crossfeed");
	if (key == "mix") return Playback::tr("Downmix");
	if (key == "dsdFilter") return Playback::tr("DSD to PCM, its filter");
	if (key == "dsdUp") return Playback::tr("DSD to PCM, its level");
	if (key == "filter") return Playback::tr("Resampling filter");
	if (key == "upsampling") return Playback::tr("Upsampling");
	if (key == "upsampleTo") return Playback::tr("Upsampling, the rate");
	if (key == "toDsd") return Playback::tr("Everything as DSD");
	if (key == "modulator") return Playback::tr("The modulator");
	return Playback::tr("DSD that is changed stays DSD");
}

QStringList Playback::presetChanges(const QJsonObject& from, const QJsonObject& to) const {
	QStringList changes;
	for (const char* k : kPresetKeys) {
		const QString key = QLatin1String(k);
		if (!to.contains(key) || same(from.value(key), to.value(key))) continue;
		changes << tr("%1: %2 → %3").arg(key_words(key), value_words(key, from.value(key)), value_words(key, to.value(key)));
	}
	return changes;
}

QStringList Playback::presetMissing(const QJsonObject& settings) const {
	QStringList missing;
	const QString eq = settings.value("equaliser").toString(), correction = settings.value("correction").toString();
	if (!eq.isEmpty() && !eqProfiles().contains(eq)) missing << tr("The equaliser's profile “%1” is not kept here: the equaliser is off instead.").arg(eq);
	if (!correction.isEmpty() && !corrections().contains(correction))
		missing << tr("The correction filter “%1” is not kept here: it is off instead.").arg(correction);
	return missing;
}

// What a preset would do now, said again only where it changed (a list made anew is a list whose
// buttons lose the keys).
void Playback::refreshPresets() {
	if (presets_.isEmpty() && presets_view_.isEmpty()) return;
	const QJsonObject now = currentPreset();
	QVariantList view;
	QString in_use;
	for (const QJsonValue& value : presets_) {
		const QJsonObject p = value.toObject();
		QJsonObject want = p.value("settings").toObject();
		const QStringList missing = presetMissing(want);
		if (!missing.isEmpty() && !eqProfiles().contains(want.value("equaliser").toString())) want["equaliser"] = QString();
		if (!missing.isEmpty() && !corrections().contains(want.value("correction").toString())) want["correction"] = QString();
		const QStringList changes = presetChanges(now, want);
		const QString name = p.value("name").toString();
		const bool used = changes.isEmpty() && missing.isEmpty();
		if (used && (in_use.isEmpty() || name == preset_taken_)) in_use = name;
		view.append(QVariantMap{{"name", name}, {"changes", changes}, {"missing", missing},
		                        {"storesLevel", want.contains("loudness") && want.contains("loudnessTarget")}});
	}
	for (QVariant& v : view) {
		QVariantMap m = v.toMap();
		m["inUse"] = m.value("name").toString() == in_use;
		v = m;
	}
	if (view == presets_view_ && in_use == preset_in_use_) return;
	presets_view_ = view;
	preset_in_use_ = in_use;
	emit presetsChanged();
}

bool Playback::keepPreset(const QString& typed) {
	const QString name = kept_name(typed);
	if (name.isEmpty()) return false;
	if (!presetOf(name).isEmpty()) {
		say(tr("A preset called “%1” is kept already: keep what is set now into it, or choose another name.").arg(name));
		return false;
	}
	presets_.append(QJsonObject{{"name", name}, {"settings", currentPreset()}});
	preset_taken_ = name;
	state_dirty_ = true;
	refreshPresets();
	note(tr("What is set for this output is kept as the preset “%1”.").arg(name));
	saveState();
	return true;
}

void Playback::updatePreset(const QString& name) {
	for (qsizetype i = 0; i < presets_.size(); ++i) {
		QJsonObject p = presets_.at(i).toObject();
		if (p.value("name").toString() != name) continue;
		p["settings"] = currentPreset();
		presets_.replace(i, p);
		preset_taken_ = name;
		state_dirty_ = true;
		refreshPresets();
		note(tr("The preset “%1” is what is set now.").arg(name));
		saveState();
		return;
	}
}

void Playback::usePreset(const QString& name) {
	const QJsonObject p = presetOf(name);
	if (p.isEmpty()) return;
	if (checking_) {
		say(tr("The output in use is being checked: choose a preset when the check is done."));
		return;
	}
	QJsonObject want = p.value("settings").toObject();
	const QStringList missing = presetMissing(want);
	if (!want.value("equaliser").toString().isEmpty() && !eqProfiles().contains(want.value("equaliser").toString())) want["equaliser"] = QString();
	if (!want.value("correction").toString().isEmpty() && !corrections().contains(want.value("correction").toString())) want["correction"] = QString();
	QJsonObject all = settingsOfOutput();
	const QStringList changes = presetChanges(currentPreset(), want);
	// Older presets have neither field. Leave the listener's choices alone for those.
	if (want.contains("loudnessTarget")) setLevelTarget(want.take("loudnessTarget").toDouble());
	if (want.contains("loudness")) setLevelMode(want.take("loudness").toInt());
	for (auto i = want.begin(); i != want.end(); ++i) all.insert(i.key(), i.value());
	all["preset"] = name;
	// What changes is taken on at the place heard, as one change: the player handles the requests
	// that come together in one round.
	takeSettingsOfOutput(all);
	state_dirty_ = true;
	QString words = changes.isEmpty() ? tr("The preset “%1” is in use; nothing had to change.").arg(name)
	                                  : tr("The preset “%1” is in use: %2.").arg(name, changes.join(QStringLiteral("; ")));
	if (!missing.isEmpty()) words += QLatin1Char(' ') + missing.join(QLatin1Char(' '));
	note(words);
	saveState();
}

bool Playback::renamePreset(const QString& name, const QString& typed) {
	const QString to = kept_name(typed);
	if (to.isEmpty() || to == name) return false;
	if (!presetOf(to).isEmpty()) {
		say(tr("A preset called “%1” is kept already.").arg(to));
		return false;
	}
	for (qsizetype i = 0; i < presets_.size(); ++i) {
		QJsonObject p = presets_.at(i).toObject();
		if (p.value("name").toString() != name) continue;
		p["name"] = to;
		presets_.replace(i, p);
		if (preset_taken_ == name) preset_taken_ = to;
		// Other outputs that took it last know it by its new name.
		for (auto o = per_output_.begin(); o != per_output_.end(); ++o) {
			QJsonObject settings = o.value().toObject();
			if (settings.value("preset").toString() == name) {
				settings["preset"] = to;
				o.value() = settings;
			}
		}
		state_dirty_ = true;
		refreshPresets();
		saveState();
		return true;
	}
	return false;
}

void Playback::removePreset(const QString& name) {
	for (qsizetype i = 0; i < presets_.size(); ++i) {
		if (presets_.at(i).toObject().value("name").toString() != name) continue;
		presets_.removeAt(i);
		if (preset_taken_ == name) preset_taken_.clear();
		state_dirty_ = true;
		refreshPresets();
		note(tr("The preset “%1” is taken away; what is set for the output stays as it is.").arg(name));
		saveState();
		return;
	}
}

bool Playback::exportPreset(const QString& name, const QUrl& file) {
	const QJsonObject p = presetOf(name);
	if (p.isEmpty()) return false;
	const QJsonObject settings = p.value("settings").toObject();
	QJsonObject out{{"arietta", "preset"}, {"version", 1}, {"name", name}, {"settings", settings}};
	const QString eq = settings.value("equaliser").toString();
	if (!eq.isEmpty()) {
		QFile f(eq_dir_ + QLatin1Char('/') + eq + QStringLiteral(".txt"));
		if (f.open(QIODevice::ReadOnly) && f.size() <= (1 << 20)) out["equaliserProfile"] = QString::fromUtf8(f.readAll());
	}
	const QString path = file.isLocalFile() ? file.toLocalFile() : file.toString();
	QSaveFile saved(path);
	const QByteArray bytes = QJsonDocument(out).toJson(QJsonDocument::Indented);
	if (!saved.open(QIODevice::WriteOnly) || saved.write(bytes) != bytes.size() || !saved.commit()) {
		say(tr("The preset could not be written to %1").arg(path));
		return false;
	}
	const QString correction = settings.value("correction").toString();
	note(correction.isEmpty() ? tr("The preset “%1” is written to %2.").arg(name, path)
	                          : tr("The preset “%1” is written to %2. The correction filter “%3” it names is not in it: take its files along too.")
	                                .arg(name, path, correction));
	return true;
}

bool Playback::importPreset(const QUrl& file) {
	const QString path = file.isLocalFile() ? file.toLocalFile() : file.toString();
	QFile f(path);
	if (!f.open(QIODevice::ReadOnly) || f.size() > (4 << 20)) {
		say(tr("%1 could not be read as a preset.").arg(path));
		return false;
	}
	const QJsonObject in = QJsonDocument::fromJson(f.readAll()).object();
	QString name = kept_name(in.value("name").toString());
	if (in.value("arietta").toString() != QLatin1String("preset") || in.value("version").toInt() != 1 || name.isEmpty()) {
		say(tr("%1 is no preset of Arietta's.").arg(path));
		return false;
	}
	QJsonObject settings = checked_part(in.value("settings").toObject());
	// Its equaliser's profile, kept as any imported one is (never in place of one that is kept).
	const QString text = in.value("equaliserProfile").toString();
	const QString eq = settings.value("equaliser").toString();
	if (!eq.isEmpty() && !text.isEmpty() && !parse_eq(text.toStdString(), eq.toStdString()).bands.empty()) {
		const QString as = keptEqAs(eq, text.toUtf8());
		if (!as.isEmpty()) settings["equaliser"] = as;
	}
	const QString given = name;
	for (int n = 2; !presetOf(name).isEmpty(); ++n) name = QStringLiteral("%1 %2").arg(given).arg(n);
	presets_.append(QJsonObject{{"name", name}, {"settings", settings}});
	state_dirty_ = true;
	refreshPresets();
	const QStringList missing = presetMissing(settings);
	QString words = name == given ? tr("The preset “%1” is kept; choose it to use it.").arg(name)
	                              : tr("A preset called “%1” is kept already; this one is kept as “%2”.").arg(given, name);
	if (!missing.isEmpty()) words += QLatin1Char(' ') + missing.join(QLatin1Char(' '));
	note(words);
	saveState();
	return true;
}

static QString interruptionKind(int kind) {
	switch (kind) {
	case Interruption::RanDry: return QStringLiteral("ran dry");
	case Interruption::Underruns: return QStringLiteral("device underruns");
	case Interruption::CarriedOn: return QStringLiteral("carried on after a failure");
	default: return QStringLiteral("failed");
	}
}

// Only fixed labels, stage kinds and numbers enter the history. The track's name,
// the device address, filter paths and the driver's own error text stay out.
void Playback::recordEvent(const QString& event) {
	if (events_.size() == 200) events_.removeFirst();
	events_.append(QDateTime::currentDateTime().toString(Qt::ISODateWithMs) + QStringLiteral("  ") + event);
	emit eventsChanged();
}

QString Playback::eventsText() const {
	return events_.filter(event_filter_, Qt::CaseInsensitive).join(QLatin1Char('\n'));
}

void Playback::clearEvents() {
	events_.clear();
	emit eventsChanged();
}

void Playback::recordChanges(const SessionState& was) {
	if (!state_.playing) {
		if (was.playing) recordEvent(QStringLiteral("Stopped"));
		return;
	}
	const auto& now = state_.now;
	const bool started = !was.playing || was.current_id != state_.current_id;
	if (started || state_.volume_db != was.volume_db || now.output_path != was.now.output_path || now.exact != was.now.exact ||
	    now.stream_rate != was.now.stream_rate || now.system_rate != was.now.system_rate ||
	    now.system_resampled != was.now.system_resampled || now.stage_kinds != was.now.stage_kinds) {
		QStringList parts{started ? QStringLiteral("Playing") : QStringLiteral("Path changed"), output_.kind};
		if (now.source_format.rate) parts << QStringLiteral("source %1 Hz").arg(now.source_format.rate);
		if (now.stream_rate) parts << QStringLiteral("sent %1 Hz").arg(now.stream_rate);
		if (now.system_rate) parts << QStringLiteral("system %1 Hz").arg(now.system_rate);
		for (const auto& kind : now.stage_kinds)
			if (!kind.empty()) parts << QString::fromStdString(kind);
		if (state_.volume_db < 0) parts << QStringLiteral("volume %1 dB").arg(state_.volume_db, 0, 'f', 1);
		if (now.level_db != 0) parts << QStringLiteral("level %1 dB").arg(now.level_db, 0, 'f', 1);
		if (now.system_resampled) parts << QStringLiteral("system resampling");
		parts << (now.exact ? QStringLiteral("bit-perfect") : QStringLiteral("bit-perfect unconfirmed"));
		recordEvent(parts.join(QStringLiteral(" · ")));
	}
	if (state_.paused != was.paused) recordEvent(state_.paused ? QStringLiteral("Paused") : QStringLiteral("Resumed"));
}

bool Playback::saveReport(const QUrl& file, bool events) {
	const QByteArray bytes = (events ? eventsText() : report_).toUtf8();
	QSaveFile out(file.toLocalFile());
	if (!file.isLocalFile() || bytes.isEmpty() || !out.open(QIODevice::WriteOnly) ||
	    out.write(bytes) != bytes.size() || !out.commit()) {
		say(tr("Could not save the report."));
		return false;
	}
	return true;
}

// What interrupted the sound: counted, and said in the bar with the way to the report.
void Playback::interrupted(const Interruption& what) {
	Interrupted i;
	i.at = QDateTime::currentMSecsSinceEpoch();
	i.kind = (int)what.kind;
	i.seconds = what.seconds;
	i.count = what.count;
	i.why = QString::fromStdString(what.why);
	i.output = outputKey(output_);
	interrupted_.push_back(i);
	QString event = output_.kind + QStringLiteral(" · ") + interruptionKind(i.kind);
	if (what.kind == Interruption::RanDry) event += QStringLiteral(" · %1 s").arg(i.seconds, 0, 'f', 3);
	if (what.kind == Interruption::Underruns) event += QStringLiteral(" · %1").arg(i.count);
	recordEvent(event);
	if (interrupted_.size() > 2000) interrupted_.erase(interrupted_.begin(), interrupted_.begin() + 1000);
	// A failure was said already by the player (its words, and what came of it); the rest is said here.
	if (what.kind == Interruption::RanDry)
		note(tr("The sound stopped for %1 s: nothing came to the output in time (the computer was busy, or the music came too slowly from where it is).")
		         .arg(QLocale().toString(what.seconds, 'f', what.seconds < 0.1 ? 3 : 2)));
	else if (what.kind == Interruption::Underruns)
		note(tr("The device ran dry %n time(s), and its driver brought it back.", "", (int)what.count));
	if (!message_.isEmpty()) {
		message_action_ = QStringLiteral("report");
		emit messageActionChanged();
	}
	emit diagnosticsChanged();
}

void Playback::countAgain() {
	const QString key = outputKey(output_);
	counted_since_.insert(key, QDateTime::currentMSecsSinceEpoch());
	std::erase_if(interrupted_, [&](const Interrupted& i) { return i.output == key; });
	emit diagnosticsChanged();
}

static QString when_words(qint64 ms) {
	const QDateTime at = QDateTime::fromMSecsSinceEpoch(ms);
	const QDate today = QDate::currentDate();
	const QString time = QLocale().toString(at.time(), QLocale::ShortFormat);
	if (at.date() == today) return time;
	if (at.date() == today.addDays(-1)) return Playback::tr("yesterday at %1").arg(time);
	return QLocale().toString(at, QLocale::ShortFormat);
}

static QString line_of(int kind, double seconds, quint64 count, const QString& why) {
	switch (kind) {
	case Interruption::RanDry: return Playback::tr("nothing came to the output in time: %1 s of silence").arg(QLocale().toString(seconds, 'f', seconds < 0.1 ? 3 : 2));
	case Interruption::Underruns: return Playback::tr("the device ran dry %n time(s), and its driver brought it back", "", (int)count);
	case Interruption::CarriedOn: return Playback::tr("the output failed (%1) and was opened again where the music was").arg(why);
	default: return Playback::tr("the output failed (%1), and playing stopped").arg(why);
	}
}

QVariantMap Playback::diagnostics() const {
	const QString key = outputKey(output_);
	const qint64 since = counted_since_.value(key, QDateTime::currentMSecsSinceEpoch());
	int dry = 0, carried = 0, failed = 0;
	quint64 underruns = 0;
	double dry_seconds = 0;
	QStringList lines;
	for (auto i = interrupted_.rbegin(); i != interrupted_.rend(); ++i) {
		if (i->output != key || i->at < since) continue;
		switch (i->kind) {
		case Interruption::RanDry:
			++dry;
			dry_seconds += i->seconds;
			break;
		case Interruption::Underruns: underruns += i->count; break;
		case Interruption::CarriedOn: ++carried; break;
		default: ++failed; break;
		}
		if (lines.size() < 20) lines << QStringLiteral("%1 · %2").arg(when_words(i->at), line_of(i->kind, i->seconds, i->count, i->why));
	}
	const qint64 minutes = std::max<qint64>(0, (QDateTime::currentMSecsSinceEpoch() - since) / 60000);
	const QString span = minutes < 60 ? tr("%n minute(s)", "", (int)minutes) : tr("%n hour(s)", "", (int)(minutes / 60));
	return {{"since", since},
	        {"sinceText", tr("Since %1 (%2), on this output").arg(when_words(since), span)},
	        {"ranDry", dry},
	        {"ranDrySeconds", dry_seconds},
	        {"underruns", (qulonglong)underruns},
	        {"carriedOn", carried},
	        {"failed", failed},
	        {"any", dry + carried + failed + (int)underruns > 0},
	        {"lines", lines}};
}

// For the report, in English as the rest of it is.
QString Playback::interruptionsText() const {
	const QVariantMap d = diagnostics();
	const QDateTime since = QDateTime::fromMSecsSinceEpoch(d.value("since").toLongLong());
	QString out = QStringLiteral("  What interrupted the sound since %1 (%2 minutes): ").arg(since.toString(Qt::ISODate)).arg((QDateTime::currentMSecsSinceEpoch() - d.value("since").toLongLong()) / 60000);
	if (!d.value("any").toBool()) return out + QStringLiteral("nothing.\n");
	out += QStringLiteral("ran dry %1 times (%2 s of silence in all), %3 device underruns recovered, carried on after %4 failures, %5 failures that stopped playing.\n")
	           .arg(d.value("ranDry").toInt())
	           .arg(d.value("ranDrySeconds").toDouble(), 0, 'f', 2)
	           .arg(d.value("underruns").toULongLong())
	           .arg(d.value("carriedOn").toInt())
	           .arg(d.value("failed").toInt());
	const QString key = outputKey(output_);
	int n = 0;
	for (auto i = interrupted_.rbegin(); i != interrupted_.rend() && n < 20; ++i) {
		if (i->output != key || i->at < d.value("since").toLongLong()) continue;
		++n;
		out += QStringLiteral("    %1 %2 %3\n")
		           .arg(QDateTime::fromMSecsSinceEpoch(i->at).toString(Qt::ISODate), interruptionKind(i->kind),
		                i->kind == Interruption::RanDry ? QString::number(i->seconds, 'f', 3) + QStringLiteral(" s")
		                : i->kind == Interruption::Underruns ? QString::number(i->count)
		                                                     : QString());
	}
	return out;
}
