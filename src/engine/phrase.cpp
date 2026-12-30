// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/phrase.h"

#include <cmath>
#include <cstdarg>
#include <cstdio>

namespace arietta {

namespace {

// A sentence as long as it gets.
[[gnu::format(printf, 1, 2)]] std::string text(const char* form, ...) {
	va_list args, again;
	va_start(args, form);
	va_copy(again, args);
	const int length = std::vsnprintf(nullptr, 0, form, args);
	va_end(args);
	std::string out(length > 0 ? (size_t)length : 0, '\0');
	if (length > 0) std::vsnprintf(out.data(), out.size() + 1, form, again);
	va_end(again);
	return out;
}

std::string quoted(const std::string& name) { return "\"" + name + "\""; }
std::string to(const std::string& device) { return device.empty() ? std::string() : " to " + device; }
const char* s_of(unsigned n) { return n == 1 ? "" : "s"; }

std::string joined(const std::vector<std::string>& parts, const char* separator, size_t from = 0) {
	std::string out;
	for (size_t i = from; i < parts.size(); ++i) {
		if (i > from) out += separator;
		out += parts[i];
	}
	return out;
}

// "-12.0 dB" for a linear volume factor.
std::string decibels(double factor) {
	if (!(factor > 0)) return "silent";
	const double db = 20.0 * std::log10(factor);
	if (std::fabs(db) < 0.05) return db < 0 ? "just below full" : db > 0 ? "just above full" : "at full";
	return text("%+.1f dB", db);
}

std::string volume_text(double lowest, double highest) {
	const std::string low = decibels(lowest), high = decibels(highest);
	if (lowest == 1.0) return high;
	if (lowest <= 0 && highest > 0) return low + " to " + high;      // (not silent altogether)
	return highest == 1.0 || low == high ? low : low + " to " + high;
}

// "1.5", "0.75", "2".
std::string plain(double x) {
	std::string s = text("%.2f", x);
	while (s.back() == '0') s.pop_back();
	if (s.back() == '.') s.pop_back();
	return s;
}

const char* ringing(double how, const char* none, const char* little) { return how == 2 ? none : how == 1 ? little : ""; }

}  // namespace

unsigned Fact::whole(size_t i) const {
	const double n = number(i);
	return n >= 0 && n < 4e9 ? (unsigned)n : 0;
}

const std::string& Fact::name(size_t i) const {
	static const std::string none;
	return i < names.size() ? names[i] : none;
}

Fact fact(Phrase phrase, std::vector<double> numbers, std::vector<std::string> names) {
	Fact s;
	s.phrase = phrase;
	s.numbers = std::move(numbers);
	s.names = std::move(names);
	s.words = in_english(s);
	return s;
}

std::string joined(const std::vector<Fact>& all, const char* separator) {
	std::string out;
	for (const Fact& s : all) {
		if (!out.empty()) out += separator;
		out += s.words;
	}
	return out;
}

std::string in_english(const Fact& s) {
	const auto n = [&](size_t i) { return s.number(i); };
	const auto khz = [&](size_t i) { return s.number(i) / 1000.0; };
	switch (s.phrase) {
	case Phrase::Words:
	case Phrase::Count: break;

	case Phrase::DsdByFfmpeg: return "DSD converted to PCM by FFmpeg";
	case Phrase::DsdToPcm:
		return text("DSD%u converted to %.1f kHz PCM by Arietta (flat to %.0f kHz, nothing above %.0f kHz%s)", s.whole(0), khz(1), khz(2), khz(3),
		            s.flag(4) ? ", 6 dB up: the reference level at full scale" : "");
	case Phrase::Dithered:
		return (s.whole(0) == 0 ? std::string("float audio") : text("%u-bit audio", s.whole(0))) + text(" reduced to %u bits with %sdither by Arietta", s.whole(1), s.flag(2) ? "noise-shaped " : "");
	case Phrase::Resampled:
		return text("%.1f kHz resampled to %.1f kHz by Arietta (flat to %.1f kHz, nothing above %.1f kHz%s)", khz(0), khz(1), khz(2), khz(3),
		            ringing(n(4), ", no ringing before a sound", ", little ringing before a sound"));
	case Phrase::MonoOnBoth: return "one channel, sent to the left and the right loudspeaker alike";
	case Phrase::Placed: return s.name(0) + text(" placed among the device's %u channels (the others stay silent)", s.whole(0));
	case Phrase::DeviceOrder: return "channels put in the device's order";
	case Phrase::MixedDown: {
		std::string notes = n(0) == 1 ? "without the bass effects channel" : n(0) == 2 ? "with the bass effects channel" : "";
		const auto add = [&](const std::string& note) { notes += (notes.empty() ? "" : ", ") + note; };
		if (s.flag(1)) add(text("the centre at %.1f dB", n(2)));
		if (n(3) == 2) add("the surrounds left out");
		else if (n(3) == 1) add(text("the surrounds at %.1f dB", n(4)));
		if (n(5) > 0) add(text("%.1f dB lower so that it cannot clip", n(5)));
		return s.name(0) + " mixed down to " + s.name(1) + " by Arietta" + (notes.empty() ? "" : " (" + notes + ")");
	}
	case Phrase::Equalised:
		return "equalised by Arietta (" + (s.name(0).empty() ? std::string() : quoted(s.name(0)) + ", ") + text("%u filter%s", s.whole(0), s_of(s.whole(0))) +
		       (n(1) > 0 ? text(", %.1f dB lower so that what it raises cannot clip", n(1)) : "") + ")";
	case Phrase::Corrected: {
		std::string said = "correction filter applied by Arietta (" + (s.name(0).empty() ? std::string() : quoted(s.name(0)) + ", ") + text("%u point%s", s.whole(0), s_of(s.whole(0)));
		if (n(1) != n(2)) {
			said += text(", made for %.1f kHz and brought to %.1f kHz", khz(1), khz(2));
			if (n(3) > 0) said += text(" so that nothing above %.1f kHz comes through", khz(3));
			if (n(4) > 0) said += text(", which lowers what lies above %.1f kHz", khz(4));
		}
		if (n(5) > 0) said += text(", %.1f dB lower so that what it raises cannot clip", n(5));
		return said + ")";
	}
	case Phrase::MadeMono: return "stereo mixed to mono by Arietta";
	case Phrase::Crossfed:
		return "crossfeed by Arietta (" + (s.name(0).empty() ? std::string() : s.name(0) + ": ") + text("%.0f Hz, %.1f dB; played %.1f dB lower to make room for it)", n(0), n(1), n(2));
	case Phrase::MadeIntoDsd:
		return text("%.1f kHz PCM made into DSD%u by Arietta (full scale at the DSD reference level, flat to %.1f kHz%s, a modulator of order %u that %skeeps its noise out of the band below %.0f kHz)", khz(0),
		            s.whole(1), khz(2), ringing(n(3), " with no ringing before a sound", " with little ringing before a sound"), s.whole(4), s.flag(5) ? "looks 64 samples ahead and " : "", khz(6));
	case Phrase::VolumeBeforeDsd: return text("the volume at %.1f dB by Arietta, before the DSD is made anew (a change is heard as late as what is queued)", n(0));
	case Phrase::SilentBeforeDsd: return "silenced by Arietta's volume, before the DSD is made anew";
	case Phrase::Deemphasised: return "de-emphasis by Arietta (the disc was mastered with pre-emphasis, a treble boost)";
	case Phrase::SpedUp: {
		std::string said;
		if (n(0) != 1.0) said = "played at " + plain(n(0)) + " times its speed";
		if (n(1) != 0) {
			const double by = std::fabs(n(1));
			const std::string pitch = plain(by) + (by == 1 ? " semitone " : " semitones ") + (n(1) > 0 ? "higher" : "lower");
			said += said.empty() ? pitch + ", at its own speed" : ", " + pitch;
		} else if (!said.empty()) {
			said += ", at its own pitch";
		}
		return said + " (Rubber Band)";
	}
	case Phrase::Crossfaded: return text("laid over the end of the track before (a crossfade of %.1f s)", n(0));
	case Phrase::Levelled:
		return text("%.1f dB %s by Arietta (%s", std::fabs(n(0)), n(0) < 0 ? "lower" : "higher", s.flag(1) ? "the album's loudness" : "the track's loudness") +
		       (s.flag(2) ? text("; %.1f dB would clip)", n(3)) : ")");
	case Phrase::RoomForPeaks:
		return text("%.1f dB lower by Arietta (room for %s)", std::fabs(n(0)),
		            s.flag(2) ? s.flag(1) ? "the album's peaks, which go above full scale in or between the samples of its lossy files"
		                                  : "its peaks, which go above full scale in or between the samples of this lossy file"
		            : s.flag(1) ? "the album's peaks between samples at the new rate"
		                        : "the peaks between its samples, which its new rate brings out");

	case Phrase::NotMeasuredDisc: return "a disc in the drive is not measured";
	case Phrase::LoudnessNotKnown: return "its loudness is not known";
	case Phrase::DsdAsDsd: return "DSD goes out as DSD";

	case Phrase::NoSound: return "no sound: playing into nothing";
	case Phrase::NativeDsd: return "native DSD" + (s.name(1).empty() ? std::string() : " (" + s.name(1) + ")") + to(s.name(0));
	case Phrase::Dop: return text("DSD over PCM (DoP, %.1f kHz)", khz(0)) + to(s.name(0));
	case Phrase::CodedStream:
		return s.name(1) + " stream" + (s.name(2).empty() ? std::string() : " with " + s.name(2)) + to(s.name(0)) + (s.flag(0) ? ", as the file has it, for the receiver to decode" : "");
	case Phrase::BitPerfect:
	case Phrase::Unprocessed:
		return (s.phrase == Phrase::BitPerfect ? "bit-perfect" : "unprocessed") + to(s.name(0)) + text(" (%.1f kHz", khz(0)) + (s.name(1).empty() ? std::string() : ", " + s.name(1)) + ")";
	case Phrase::PcmTo: return text("%.1f kHz", khz(0)) + to(s.name(0));

	case Phrase::OverBluetooth: return "it goes out over Bluetooth, which compresses it";
	case Phrase::NoSoundDevice: return quoted(s.name(0)) + " is not a sound device but a filter or virtual output";
	case Phrase::EncodedByAlsa: return "encoded to " + s.name(0) + " by ALSA, which leaves things out";
	case Phrase::NotOpenForDsd: return "the device was not opened for DSD";
	case Phrase::OtherOutputsDsd: return "it is allowed for another output, not for " + quoted(s.name(0));
	case Phrase::GoesAlsoTo: return "it goes to " + quoted(joined(s.names, "\" and \"")) + " as well";
	case Phrase::ChannelsCrossed: return "its channels are not linked one to one";
	case Phrase::SystemResamples: return text("resampled by the sound system, %.1f kHz to %.1f kHz", khz(0), khz(1));
	case Phrase::FollowsClock: return "resampled by the sound system to follow the clock of " + quoted(s.name(0));
	case Phrase::OpenForDsd: return "the device is open for DSD, not for PCM";
	case Phrase::DriverResamples: return text("the device runs at %.1f kHz, so its driver resamples", khz(0));
	case Phrase::FewerBits: return "the device format " + s.name(0) + text(" carries %u of the %u bits", s.whole(0), s.whole(1));
	// (Extra loudspeakers may simply be silent after a move. The counts alone cannot prove mixing.)
	case Phrase::ToMoreChannels: return text("%u channel%s sent to a %u-channel output", s.whole(0), s_of(s.whole(0)), s.whole(1));
	case Phrase::SystemMixesDown: return text("%u channels are mixed to %u", s.whole(0), s.whole(1));
	case Phrase::OtherSpeakers: return "the audio is for " + s.name(0) + ", the device has " + s.name(1) + ": the sound system mixes the channels";
	case Phrase::FloatMixer: return "the sound system keeps 24 of the 32 bits";
	case Phrase::MutedHere: return "muted by Arietta";
	case Phrase::VolumeHere: return "volume " + decibels(n(0)) + " by Arietta" + (s.whole(1) > 0 ? text(", with %sdither to %u bits", s.flag(2) ? "noise-shaped " : "", s.whole(1)) : "");
	case Phrase::ReducedHere: return text("reduced to %u bits with %sdither by Arietta", s.whole(0), s.flag(1) ? "noise-shaped " : "");
	case Phrase::VolumeGliding: return "volume gliding back to full";
	case Phrase::StreamMuted: return "the stream is muted";
	case Phrase::StreamVolume: return "stream volume " + volume_text(n(0), n(1));
	case Phrase::DeviceMuted: return "the device is muted in software";
	case Phrase::DeviceVolume: return "device volume " + volume_text(n(0), n(1)) + " applied in software";
	case Phrase::SystemAddsNoise: return "the sound system adds noise to the lowest bits (its setting dither.noise)";
	case Phrase::SystemFilters: return "the sound system has a filter of its own in the way (its setting audioconvert.filter-graph)";
	case Phrase::SystemDithers: return "the sound system dithers it (its setting dither.method: " + s.name(0) + ")";
	case Phrase::SharedWith: return "shared with " + joined(s.names, ", ");
	case Phrase::PassedOn: return quoted(joined(s.names, "\" and \"", 1)) + (s.names.size() > 2 ? " are given what " : " is given what ") + quoted(s.name(0)) + " is given";

	case Phrase::WhichDevice: return "the output device";
	case Phrase::DeviceFormat: return "the device format";
	case Phrase::ChannelLinks: return text("the links of all %u channels (there ", s.whole(0)) + (n(1) == 1 ? std::string("is one") : text("are %u", s.whole(1))) + ")";
	case Phrase::SystemRate: return "the rate of the sound system";
	case Phrase::WhoseClock: return "whose clock the device follows";
	case Phrase::DeviceRate: return "the rate of the device";
	case Phrase::StreamVolumeUnknown: return "the stream volume";
	case Phrase::DeviceVolumeUnknown: return "the device volume";
	case Phrase::WindowsEffects: return "Windows' sound effects for " + s.name(0);
	case Phrase::WindowsLimiter: return "what Windows' audio engine does to the loudest samples (its limiter)";
	case Phrase::AlsaSoftVolume: return "the volume of ALSA's softvol plugin";
	case Phrase::AlsaPlugin: return "what ALSA's plugin \u201c" + s.name(0) + "\u201d does with the samples";
	case Phrase::SoundServer: return "what " + s.name(0) + " does with the samples (it may mix in other programs' sound and change the rate and the volume)";
	case Phrase::AlsaMixer: return "other programs' sound that ALSA's mixer (dmix) may add";
	case Phrase::AsioToWindows: return "what " + s.name(0) + " does with the sound (it hands it on to Windows' own sound system)";
	case Phrase::AsioToEngine: return "what " + s.name(0) + " does with the sound (it hands it on to Windows' audio engine)";
	case Phrase::AsioKernelStreaming: return "what " + s.name(0) + " does with the sound (no driver of the device's maker: it reaches the device through Windows' kernel streaming)";
	case Phrase::AsioToJack: return "what " + s.name(0) + " does with the sound (it hands it on to JACK)";
	case Phrase::AsioMixer: return "what " + s.name(0) + " does with the sound (a mixer)";

	case Phrase::Direct: return "direct and exclusive, no sound system in between";
	case Phrase::AsioAlone: return "through its ASIO® driver: nothing of Windows' in between";
	case Phrase::AsioThrough: return "through the ASIO® driver " + s.name(0);
	case Phrase::WindowsExclusive: return "exclusive: nothing of Windows' in between";
	case Phrase::WindowsShared: return "through Windows' audio engine, shared";

	case Phrase::OwnControlMuted: return "the device's own volume control is muted";
	case Phrase::OwnControl:
		return (n(1) - n(0) < 0.05 ? text("the device's own volume control at %.1f dB", n(1)) : text("the device's own volume control at %.1f to %.1f dB", n(0), n(1))) +
		       (s.flag(2) ? ", set there by Arietta for DSD" : "");
	}
	return s.words;
}

std::string in_english(const WayFacts& way) {
	std::string line = way.head.words;
	if (!way.changes.empty()) line += "; not bit-perfect: " + joined(way.changes, "; ");
	if (!way.unknown.empty()) line += "; not checked yet: " + joined(way.unknown, ", ");
	if (!way.how.empty()) line += " (" + way.how.words + ")";
	if (!way.then.empty()) line += "; then " + way.then.words;
	if (!way.endpoint.empty()) line += (line.empty() ? "to " : "; on ") + std::string("Arietta's endpoint \"") + way.endpoint + "\" over the network, every byte checked on arrival";
	return line;
}

}  // namespace arietta
