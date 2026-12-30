// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "path_words.h"

#include <QLocale>
#include <QStringList>

#include <cmath>

using arietta::AudioFormat;
using arietta::Fact;
using arietta::Phrase;
using arietta::WayFacts;

namespace {

QString text(const std::string& s) { return QString::fromStdString(s); }

QString figure(double x, int decimals) {
	QLocale here;
	here.setNumberOptions(QLocale::OmitGroupSeparator);
	return here.toString(x, 'f', decimals);
}

// "44.1", "48".
QString khz(double hz) {
	const double tenths = std::round(hz / 100.0);
	return figure(tenths / 10.0, std::fmod(tenths, 10.0) == 0.0 ? 0 : 1);
}

QString db(double x) { return figure(x, 1); }

// "1.5", "0.75", "2".
QString plain(double x) {
	const double hundredths = std::round(x * 100.0);
	return figure(x, std::fmod(hundredths, 100.0) == 0.0 ? 0 : std::fmod(hundredths, 10.0) == 0.0 ? 1 : 2);
}

QString list(const QStringList& parts) { return parts.join(QStringLiteral(", ")); }

}  // namespace

QString PathWords::of(const Fact& s) {
	const auto n = [&](size_t i) { return s.number(i); };
	const auto name = [&](size_t i) { return text(s.name(i)); };
	const auto quoted = [&](size_t i) { return tr("\"%1\"", "a name").arg(name(i)); };
	const auto names = [&](size_t from) {
		QString all;
		for (size_t i = from; i < s.names.size(); ++i) all = i == from ? quoted(i) : tr("%1 and %2", "names").arg(all, quoted(i));
		return all;
	};
	const auto layout = [&](size_t i) {
		const QString called = name(i);
		return called == QLatin1String("mono") ? tr("mono") : called == QLatin1String("stereo") ? tr("stereo") : called == QLatin1String("quad") ? tr("quad") : called;
	};
	// The volume the sound system applies, as a factor: "-12.0 dB".
	const auto level = [](double factor) {
		if (!(factor > 0)) return tr("silent");
		const double by = 20.0 * std::log10(factor);
		if (std::fabs(by) < 0.05) return by < 0 ? tr("just below full") : by > 0 ? tr("just above full") : tr("at full");
		return tr("%1 dB").arg((by > 0 ? QStringLiteral("+") : QString()) + db(by));
	};
	const auto levels = [&] {
		const QString low = level(n(0)), high = level(n(1));
		if (n(0) == 1.0) return high;
		const bool some_silent = n(0) <= 0 && n(1) > 0;
		return !some_silent && (n(1) == 1.0 || low == high) ? low : tr("%1 to %2", "from the lowest channel to the highest").arg(low, high);
	};
	const auto to_device = [&](const QString& what) { return s.name(0).empty() ? what : tr("%1 to %2", "what goes to which device").arg(what, name(0)); };

	switch (s.phrase) {
	case Phrase::Words:
	case Phrase::Count: break;

	case Phrase::DsdByFfmpeg: return tr("DSD converted to PCM by FFmpeg");
	case Phrase::DsdToPcm: {
		QStringList notes{tr("flat to %1 kHz").arg(figure(n(2) / 1000.0, 0)), tr("nothing above %1 kHz").arg(figure(n(3) / 1000.0, 0))};
		if (s.flag(4)) notes << tr("6 dB up: the reference level at full scale");
		return tr("DSD%1 converted to %2 kHz PCM by Arietta (%3)").arg(QString::number(s.whole(0)), khz(n(1)), list(notes));
	}
	case Phrase::Dithered:
		if (s.whole(0) == 0) return (s.flag(2) ? tr("float audio reduced to %1 bits with noise-shaped dither by Arietta") : tr("float audio reduced to %1 bits with dither by Arietta")).arg(s.whole(1));
		return (s.flag(2) ? tr("%1-bit audio reduced to %2 bits with noise-shaped dither by Arietta") : tr("%1-bit audio reduced to %2 bits with dither by Arietta")).arg(s.whole(0)).arg(s.whole(1));
	case Phrase::Resampled: {
		QStringList notes{tr("flat to %1 kHz").arg(khz(n(2))), tr("nothing above %1 kHz").arg(khz(n(3)))};
		if (n(4) == 1) notes << tr("little ringing before a sound");
		else if (n(4) == 2) notes << tr("no ringing before a sound");
		return tr("%1 kHz resampled to %2 kHz by Arietta (%3)").arg(khz(n(0)), khz(n(1)), list(notes));
	}
	case Phrase::MonoOnBoth: return tr("one channel, sent to the left and the right loudspeaker alike");
	case Phrase::Placed: return tr("%1 placed among the device's %2 channels (the others stay silent)").arg(layout(0), QString::number(s.whole(0)));
	case Phrase::DeviceOrder: return tr("channels put in the device's order");
	case Phrase::MixedDown: {
		QStringList notes;
		if (n(0) == 1) notes << tr("without the bass effects channel");
		else if (n(0) == 2) notes << tr("with the bass effects channel");
		if (s.flag(1)) notes << tr("the centre at %1 dB").arg(db(n(2)));
		if (n(3) == 2) notes << tr("the surrounds left out");
		else if (n(3) == 1) notes << tr("the surrounds at %1 dB").arg(db(n(4)));
		if (n(5) > 0) notes << tr("%1 dB lower so that it cannot clip").arg(db(n(5)));
		return notes.isEmpty() ? tr("%1 mixed down to %2 by Arietta").arg(layout(0), layout(1)) : tr("%1 mixed down to %2 by Arietta (%3)").arg(layout(0), layout(1), list(notes));
	}
	case Phrase::Equalised: {
		QStringList notes;
		if (!s.name(0).empty()) notes << quoted(0);
		notes << tr("%n filter(s)", "", (int)s.whole(0));
		if (n(1) > 0) notes << tr("%1 dB lower so that what it raises cannot clip").arg(db(n(1)));
		return tr("equalised by Arietta (%1)").arg(list(notes));
	}
	case Phrase::Corrected: {
		QStringList notes;
		if (!s.name(0).empty()) notes << quoted(0);
		notes << tr("%n point(s)", "of a filter", (int)s.whole(0));
		if (n(1) != n(2)) {
			notes << (n(3) > 0 ? tr("made for %1 kHz and brought to %2 kHz so that nothing above %3 kHz comes through").arg(khz(n(1)), khz(n(2)), khz(n(3)))
			                   : tr("made for %1 kHz and brought to %2 kHz").arg(khz(n(1)), khz(n(2))));
			if (n(4) > 0) notes << tr("which lowers what lies above %1 kHz").arg(khz(n(4)));
		}
		if (n(5) > 0) notes << tr("%1 dB lower so that what it raises cannot clip").arg(db(n(5)));
		return tr("correction filter applied by Arietta (%1)").arg(list(notes));
	}
	case Phrase::MadeMono: return tr("stereo mixed to mono by Arietta");
	case Phrase::Crossfed: {
		const QString how = tr("%1 Hz, %2 dB; played %3 dB lower to make room for it").arg(figure(n(0), 0), db(n(1)), db(n(2)));
		const std::string& set = s.name(0);
		return tr("crossfeed by Arietta (%1)")
		    .arg(set == "light" ? tr("light: %1", "crossfeed").arg(how) : set == "medium" ? tr("medium: %1", "crossfeed").arg(how) : set == "strong" ? tr("strong: %1", "crossfeed").arg(how) : how);
	}
	case Phrase::MadeIntoDsd: {
		const QString flat = khz(n(2)), band = figure(n(6) / 1000.0, 0);
		const QStringList notes{tr("full scale at the DSD reference level"),
		                        (n(3) == 1 ? tr("flat to %1 kHz with little ringing before a sound") : n(3) == 2 ? tr("flat to %1 kHz with no ringing before a sound") : tr("flat to %1 kHz")).arg(flat),
		                        (s.flag(5) ? tr("a modulator of order %1 that looks 64 samples ahead and keeps its noise out of the band below %2 kHz")
		                                   : tr("a modulator of order %1 that keeps its noise out of the band below %2 kHz"))
		                            .arg(QString::number(s.whole(4)), band)};
		return tr("%1 kHz PCM made into DSD%2 by Arietta (%3)").arg(khz(n(0)), QString::number(s.whole(1)), list(notes));
	}
	case Phrase::VolumeBeforeDsd: return tr("the volume at %1 dB by Arietta, before the DSD is made anew (a change is heard as late as what is queued)").arg(db(n(0)));
	case Phrase::SilentBeforeDsd: return tr("silenced by Arietta's volume, before the DSD is made anew");
	case Phrase::Deemphasised: return tr("de-emphasis by Arietta (the disc was mastered with pre-emphasis, a treble boost)");
	case Phrase::SpedUp: {
		// (A part of a semitone counts as several: "0.5 semitones".)
		const double by = std::fabs(n(1));
		const int count = by == std::floor(by) && by < 1000 ? (int)by : 2;
		const QString pitch = (n(1) > 0 ? tr("%1 semitone(s) higher", "", count) : tr("%1 semitone(s) lower", "", count)).arg(plain(by));
		if (n(0) == 1.0) return tr("%1, at its own speed (Rubber Band)", "semitones higher or lower").arg(pitch);
		return n(1) == 0 ? tr("played at %1 times its speed, at its own pitch (Rubber Band)").arg(plain(n(0))) : tr("played at %1 times its speed, %2 (Rubber Band)").arg(plain(n(0)), pitch);
	}
	case Phrase::Crossfaded: return tr("laid over the end of the track before (a crossfade of %1 s)").arg(figure(n(0), 1));
	case Phrase::Levelled: {
		const QString why = s.flag(2) ? (s.flag(1) ? tr("the album's loudness; %1 dB would clip") : tr("the track's loudness; %1 dB would clip")).arg(db(n(3)))
		                    : s.flag(1) ? tr("the album's loudness") : tr("the track's loudness");
		return (n(0) < 0 ? tr("%1 dB lower by Arietta (%2)") : tr("%1 dB higher by Arietta (%2)")).arg(db(std::fabs(n(0))), why);
	}
	case Phrase::RoomForPeaks:
		return tr("%1 dB lower by Arietta (%2)").arg(db(std::fabs(n(0))),
		    s.flag(2) ? s.flag(1) ? tr("room for the album's peaks, which go above full scale in or between the samples of its lossy files")
		                          : tr("room for its peaks, which go above full scale in or between the samples of this lossy file")
		    : s.flag(1) ? tr("room for the album's peaks between samples at the new rate")
		                : tr("room for the peaks between its samples, which its new rate brings out"));

	case Phrase::NotMeasuredDisc: return tr("a disc in the drive is not measured");
	case Phrase::LoudnessNotKnown: return tr("its loudness is not known");
	case Phrase::DsdAsDsd: return tr("DSD goes out as DSD");

	case Phrase::NoSound: return tr("no sound: playing into nothing");
	case Phrase::NativeDsd: return to_device(s.name(1).empty() ? tr("native DSD") : tr("native DSD (%1)").arg(name(1)));
	case Phrase::Dop: return to_device(tr("DSD over PCM (DoP, %1 kHz)").arg(khz(n(0))));
	case Phrase::CodedStream: {
		const QString what = to_device(s.name(2).empty() ? tr("%1 stream", "Dolby Digital").arg(name(1)) : tr("%1 stream with %2", "Dolby Digital Plus, Atmos").arg(name(1), name(2)));
		return s.flag(0) ? tr("%1, as the file has it, for the receiver to decode", "a stream").arg(what) : what;
	}
	case Phrase::BitPerfect:
	case Phrase::Unprocessed: {
		const QString what = to_device(s.phrase == Phrase::BitPerfect ? tr("bit-perfect") : tr("unprocessed"));
		return s.name(1).empty() ? tr("%1 (%2 kHz)", "bit-perfect to a device").arg(what, khz(n(0))) : tr("%1 (%2 kHz, %3)", "bit-perfect to a device").arg(what, khz(n(0)), name(1));
	}
	case Phrase::PcmTo: return to_device(tr("%1 kHz").arg(khz(n(0))));

	case Phrase::OverBluetooth: return tr("it goes out over Bluetooth, which compresses it");
	case Phrase::NoSoundDevice: return tr("%1 is not a sound device but a filter or virtual output").arg(quoted(0));
	case Phrase::EncodedByAlsa: return tr("encoded to %1 by ALSA, which leaves things out").arg(name(0));
	case Phrase::NotOpenForDsd: return tr("the device was not opened for DSD");
	case Phrase::OtherOutputsDsd: return tr("it is allowed for another output, not for %1", "DSD over PCM").arg(quoted(0));
	case Phrase::GoesAlsoTo: return tr("it goes to %1 as well").arg(names(0));
	case Phrase::ChannelsCrossed: return tr("its channels are not linked one to one");
	case Phrase::SystemResamples: return tr("resampled by the sound system, %1 kHz to %2 kHz").arg(khz(n(0)), khz(n(1)));
	case Phrase::FollowsClock: return tr("resampled by the sound system to follow the clock of %1").arg(quoted(0));
	case Phrase::OpenForDsd: return tr("the device is open for DSD, not for PCM");
	case Phrase::DriverResamples: return tr("the device runs at %1 kHz, so its driver resamples").arg(khz(n(0)));
	case Phrase::FewerBits: return tr("the device format %1 carries %2 of the %3 bits").arg(name(0), QString::number(s.whole(0)), QString::number(s.whole(1)));
	case Phrase::ToMoreChannels: return tr("%n channel(s) sent to a %1-channel output", "", (int)s.whole(0)).arg(s.whole(1));
	case Phrase::SystemMixesDown: return tr("%1 channels are mixed to %2").arg(s.whole(0)).arg(s.whole(1));
	case Phrase::OtherSpeakers: return tr("the audio is for %1, the device has %2: the sound system mixes the channels").arg(layout(0), layout(1));
	case Phrase::FloatMixer: return tr("the sound system keeps 24 of the 32 bits");
	case Phrase::MutedHere: return tr("muted by Arietta");
	case Phrase::VolumeHere:
		if (s.whole(1) == 0) return tr("volume %1 by Arietta").arg(level(n(0)));
		return (s.flag(2) ? tr("volume %1 by Arietta, with noise-shaped dither to %2 bits") : tr("volume %1 by Arietta, with dither to %2 bits")).arg(level(n(0))).arg(s.whole(1));
	case Phrase::ReducedHere: return (s.flag(1) ? tr("reduced to %1 bits with noise-shaped dither by Arietta") : tr("reduced to %1 bits with dither by Arietta")).arg(s.whole(0));
	case Phrase::VolumeGliding: return tr("volume gliding back to full");
	case Phrase::StreamMuted: return tr("the stream is muted", "Arietta's, in the sound system's mixer");
	case Phrase::StreamVolume: return tr("stream volume %1", "Arietta's, in the sound system's mixer").arg(levels());
	case Phrase::DeviceMuted: return tr("the device is muted in software");
	case Phrase::DeviceVolume: return tr("device volume %1 applied in software").arg(levels());
	case Phrase::SystemAddsNoise: return tr("the sound system adds noise to the lowest bits (its setting %1)").arg(QStringLiteral("dither.noise"));
	case Phrase::SystemFilters: return tr("the sound system has a filter of its own in the way (its setting %1)").arg(QStringLiteral("audioconvert.filter-graph"));
	case Phrase::SystemDithers: return tr("the sound system dithers it (its setting %1)").arg(QStringLiteral("dither.method: ") + name(0));
	case Phrase::SharedWith: {
		QStringList programs;
		for (const std::string& program : s.names) programs << (program == "Windows' own sounds" ? tr("Windows' own sounds") : program == "another program" ? tr("another program") : text(program));
		return tr("shared with %1", "other programs").arg(list(programs));
	}
	case Phrase::PassedOn: return (s.names.size() > 2 ? tr("%1 are given what %2 is given", "outputs") : tr("%1 is given what %2 is given", "outputs")).arg(names(1), quoted(0));

	case Phrase::WhichDevice: return tr("the output device");
	case Phrase::DeviceFormat: return tr("the device format");
	case Phrase::ChannelLinks: return tr("the links of all %1 channels (there are %n)", "", (int)s.whole(1)).arg(s.whole(0));
	case Phrase::SystemRate: return tr("the rate of the sound system");
	case Phrase::WhoseClock: return tr("whose clock the device follows");
	case Phrase::DeviceRate: return tr("the rate of the device");
	case Phrase::StreamVolumeUnknown: return tr("the stream volume", "Arietta's, in the sound system's mixer");
	case Phrase::DeviceVolumeUnknown: return tr("the device volume");
	case Phrase::WindowsEffects: return tr("Windows' sound effects for %1").arg(name(0));
	case Phrase::WindowsLimiter: return tr("what Windows' audio engine does to the loudest samples (its limiter)");
	case Phrase::AlsaSoftVolume: return tr("the volume of ALSA's softvol plugin");
	case Phrase::AlsaPlugin: return tr("what ALSA's plugin \u201c%1\u201d does with the samples").arg(name(0));
	case Phrase::SoundServer: return tr("what %1 does with the samples (it may mix in other programs' sound and change the rate and the volume)").arg(name(0));
	case Phrase::AlsaMixer: return tr("other programs' sound that ALSA's mixer (dmix) may add");
	case Phrase::AsioToWindows: return tr("what %1 does with the sound (it hands it on to Windows' own sound system)").arg(name(0));
	case Phrase::AsioToEngine: return tr("what %1 does with the sound (it hands it on to Windows' audio engine)").arg(name(0));
	case Phrase::AsioKernelStreaming: return tr("what %1 does with the sound (no driver of the device's maker: it reaches the device through Windows' kernel streaming)").arg(name(0));
	case Phrase::AsioToJack: return tr("what %1 does with the sound (it hands it on to JACK)").arg(name(0));
	case Phrase::AsioMixer: return tr("what %1 does with the sound (a mixer)").arg(name(0));

	case Phrase::Direct: return tr("direct and exclusive, no sound system in between");
	case Phrase::AsioAlone: return tr("through its ASIO® driver: nothing of Windows' in between");
	case Phrase::AsioThrough: return tr("through the ASIO® driver %1").arg(name(0));
	case Phrase::WindowsExclusive: return tr("exclusive: nothing of Windows' in between");
	case Phrase::WindowsShared: return tr("through Windows' audio engine, shared");

	case Phrase::OwnControlMuted: return tr("the device's own volume control is muted");
	case Phrase::OwnControl: {
		const QString at = n(1) - n(0) < 0.05 ? tr("the device's own volume control at %1 dB").arg(db(n(1))) : tr("the device's own volume control at %1 to %2 dB").arg(db(n(0)), db(n(1)));
		return s.flag(2) ? tr("%1, set there by Arietta for DSD", "the device's own volume control").arg(at) : at;
	}
	}
	return text(s.words);
}

QString PathWords::of(const WayFacts& way) {
	QString line = of(way.head);
	const auto all = [](const std::vector<Fact>& facts, const QString& separator) {
		QStringList parts;
		for (const Fact& fact : facts) parts << of(fact);
		return parts.join(separator);
	};
	if (!way.changes.empty()) line = tr("%1; not bit-perfect: %2", "the way to the device").arg(line, all(way.changes, QStringLiteral("; ")));
	if (!way.unknown.empty()) line = tr("%1; not checked yet: %2", "the way to the device").arg(line, all(way.unknown, QStringLiteral(", ")));
	if (!way.how.empty()) line += QStringLiteral(" (") + of(way.how) + QLatin1Char(')');
	if (!way.then.empty()) line = tr("%1; then %2", "the way to the device").arg(line, of(way.then));
	if (way.endpoint.empty()) return line;
	const QString there = tr("\"%1\"", "a name").arg(text(way.endpoint));
	return line.isEmpty() ? tr("to Arietta's endpoint %1 over the network, every byte checked on arrival").arg(there)
	                      : tr("%1; on Arietta's endpoint %2 over the network, every byte checked on arrival", "the way to the device").arg(line, there);
}

QString PathWords::file(const std::string& codec, const AudioFormat& f) {
	const QString front = text(codec) + QStringLiteral(" · ");
	if (f.kind == arietta::SampleKind::Coded) {
		const QString stream = tr("%1 · %2 kHz · %3 ch", "a coded stream, its rate, its channels").arg(QString::fromLatin1(arietta::coding_name(f.coding)), khz(f.coded_rate)).arg(f.coded_channels);
		return front + (f.objects ? tr("%1, with %2", "a coded stream, Atmos").arg(stream, QString::fromLatin1(arietta::objects_name(f.coding))) : stream);
	}
	QString line;
	if (f.kind == arietta::SampleKind::DSD) {
		line = tr("DSD%1 · %2 MHz · %3 ch").arg(QString::number(arietta::dsd_multiple(f.rate)), figure(f.rate / 1e6, 4)).arg(f.channels);
	} else {
		const bool floats = f.pcm == arietta::PcmFormat::F32 || f.pcm == arietta::PcmFormat::F64;
		line = (floats ? tr("%1-bit float / %2 kHz · %3 ch") : tr("%1-bit / %2 kHz · %3 ch")).arg(QString::number(f.bits), khz(f.rate)).arg(f.channels);
	}
	// More than two channels: which loudspeakers, and whether the file said so itself.
	if (f.channels > 2) {
		QString speakers = text(arietta::layout_name(f.speakers(), f.channels));
		if (speakers == QLatin1String("quad")) speakers = tr("quad");
		line += QStringLiteral(" (") + (f.layout_known() ? speakers : tr("taken as %1", "loudspeakers the file does not name").arg(speakers)) + QLatin1Char(')');
	}
	return front + line;
}
