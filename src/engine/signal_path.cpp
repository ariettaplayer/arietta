// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/signal_path.h"

#include <algorithm>
#include <cmath>

namespace arietta {

namespace {

// Exactly one, and nothing near it: a factor of 0.99999 changes the samples too, and takes the
// marker off a word of DSD over PCM.
bool is_unity(double v) { return v == 1.0; }

}  // namespace

void volume_of_channels(const std::vector<double>& levels_db, PathFacts& f) {
	if (levels_db.empty()) return;
	const auto [low, high] = std::minmax_element(levels_db.begin(), levels_db.end());
	f.device_volume_min = std::pow(10.0, *low / 20.0);
	f.device_volume_max = std::pow(10.0, *high / 20.0);
}

PathFindings examine_path(const PathFacts& f) {
	PathFindings r;
	const bool native_dsd = f.transport == PathFacts::Transport::NativeDsd;

	// Which node the stream ends up in.
	if (!f.have_target) {
		r.unknown.push_back(fact(Phrase::WhichDevice));
	} else if (f.bluetooth) {
		r.changes.push_back(fact(Phrase::OverBluetooth));
	} else if (!f.hardware) {
		r.changes.push_back(fact(Phrase::NoSoundDevice, {}, {f.target}));
	}

	if (!f.encoded_to.empty()) r.changes.push_back(fact(Phrase::EncodedByAlsa, {}, {f.encoded_to}));

	if (native_dsd) {
		// The sound system links DSD exclusively and passes it through: no rate, volume or mixing to
		// check. Only the device's own format can confirm it.
		if (f.have_device_format && !f.device_is_dsd) r.changes.push_back(fact(Phrase::NotOpenForDsd));
		if (f.have_target && !f.have_device_format) r.unknown.push_back(fact(Phrase::DeviceFormat));
		r.unknown.insert(r.unknown.end(), f.unchecked.begin(), f.unchecked.end());
		return r;
	}

	if (dop_for_another(f)) r.changes.push_back(fact(Phrase::OtherOutputsDsd, {}, {f.target}));
	if (!f.also_to.empty()) r.changes.push_back(fact(Phrase::GoesAlsoTo, {}, f.also_to));
	// Every channel by a link of its own to its own place: while the links are being made, and where one is missing, not all are there.
	if (f.crossed_channels) r.changes.push_back(fact(Phrase::ChannelsCrossed));
	else if (const uint32_t all = f.device_channels != 0 ? std::min(f.device_channels, f.stream.channels) : f.stream.channels; f.linked_channels >= 0 && (uint32_t)f.linked_channels < all)
		r.unknown.push_back(fact(Phrase::ChannelLinks, {(double)all, (double)f.linked_channels}));

	// The rate of the sound system and of the device.
	if (f.graph_rate == 0) {
		r.unknown.push_back(fact(Phrase::SystemRate));
	} else if (f.graph_rate != f.stream.rate) {
		r.changes.push_back(fact(Phrase::SystemResamples, {(double)f.stream.rate, (double)f.graph_rate}));
		r.resampled = true;
	}
	// Two clocks of one rate are never quite of one rate: no other rate to ask for helps here.
	if (!f.clock_of.empty()) r.changes.push_back(fact(Phrase::FollowsClock, {}, {f.clock_of}));
	else if (f.clock_open) r.unknown.push_back(fact(Phrase::WhoseClock));
	if (f.have_target) {
		if (!f.have_device_format) {
			r.unknown.push_back(fact(Phrase::DeviceFormat));
		} else if (f.device_is_dsd) {
			r.changes.push_back(fact(Phrase::OpenForDsd));
		} else {
			if (f.device_rate == 0) {
				// It says a format without a rate (a filter or a relay in front of a device does):
				// nothing follows from that. For a sound device the rate is then still to be known.
				if (f.hardware) r.unknown.push_back(fact(Phrase::DeviceRate));
			} else if (f.device_rate != f.stream.rate && !r.resampled) {
				r.changes.push_back(fact(Phrase::DriverResamples, {(double)f.device_rate}));
				r.resampled = true;
			}
			if (!floating_pcm(f.stream.pcm) && f.device_bits < f.stream.bits)
				r.changes.push_back(fact(Phrase::FewerBits, {(double)f.device_bits, (double)f.stream.bits}, {f.device_format}));
			if (f.device_channels > f.stream.channels) {
				r.changes.push_back(fact(Phrase::ToMoreChannels, {(double)f.stream.channels, (double)f.device_channels}));
			} else if (f.device_channels != 0 && f.device_channels < f.stream.channels) {
				r.changes.push_back(fact(Phrase::SystemMixesDown, {(double)f.stream.channels, (double)f.device_channels}));
			} else if (f.device_channels != 0 && f.device_channels <= kMaxChannels) {
				// The same number of channels, but for other loudspeakers: the sound system has to
				// mix. (A device that names none of its channels takes them one by one.)
				// A channel of the audio that names no loudspeaker (one the player leaves silent
				// beside the music, as on a card of line outputs) is not compared: of the others,
				// each must be among the device's.
				bool named = true;
				for (uint32_t i = 0; i < f.device_channels; ++i) named = named && f.device_layout[i] != Channel::Unknown;
				const ChannelLayout ours = f.stream.speakers();
				bool silent_ones = false, elsewhere = false;
				for (uint32_t i = 0; i < f.stream.channels; ++i) {
					if (ours[i] == Channel::Unknown) {
						silent_ones = true;
						continue;
					}
					bool there = false;
					for (uint32_t d = 0; d < f.device_channels; ++d) there = there || f.device_layout[d] == ours[i];
					elsewhere = elsewhere || !there;
				}
				if (named && (silent_ones ? elsewhere : !same_speakers(ours, f.device_layout, f.device_channels)))
					r.changes.push_back(fact(Phrase::OtherSpeakers, {}, {layout_name(f.stream.speakers(), f.stream.channels), layout_name(f.device_layout, f.device_channels)}));
			}
		}
	}
	// The sound system mixes in 32-bit float, which holds 24 bits exactly.
	if (!f.no_mixer && f.stream.pcm == PcmFormat::S32 && f.stream.bits > 24) r.changes.push_back(fact(Phrase::FloatMixer));

	// Our own volume stage: wanted by the listener, but it does change the samples.
	if (f.own_gain <= 0.0) {
		r.changes.push_back(fact(Phrase::MutedHere));
	} else if (!is_unity(f.own_gain)) {
		r.changes.push_back(fact(Phrase::VolumeHere, {f.own_gain, f.own_bits <= 24 ? (double)f.own_bits : 0.0, f.own_shaped ? 1.0 : 0.0}));
	} else if (f.own_bits != 0 && f.own_reduces) {
		r.changes.push_back(fact(Phrase::ReducedHere, {(double)f.own_bits, f.own_shaped ? 1.0 : 0.0}));
	} else if (f.own_bits != 0) {
		r.changes.push_back(fact(Phrase::VolumeGliding));      // for a few milliseconds after it was set to full
	}

	// Volume on our stream, and volume the sound system applies for the device.
	if (!f.have_stream_volume) {
		r.unknown.push_back(fact(Phrase::StreamVolumeUnknown));
	} else {
		if (f.stream_muted) r.changes.push_back(fact(Phrase::StreamMuted));
		if (!is_unity(f.stream_volume_min) || !is_unity(f.stream_volume_max))
			r.changes.push_back(fact(Phrase::StreamVolume, {f.stream_volume_min, f.stream_volume_max}));
	}
	if (f.have_device_volume) {
		if (f.device_muted) r.changes.push_back(fact(Phrase::DeviceMuted));
		if (!is_unity(f.device_volume_min) || !is_unity(f.device_volume_max))
			r.changes.push_back(fact(Phrase::DeviceVolume, {f.device_volume_min, f.device_volume_max}));
	} else if (f.have_target && f.hardware) {
		r.unknown.push_back(fact(Phrase::DeviceVolumeUnknown));
	}

	r.changes.insert(r.changes.end(), f.converter.begin(), f.converter.end());

	// Anything else playing into the same device is mixed with our audio.
	if (!f.others.empty()) r.changes.push_back(fact(Phrase::SharedWith, {}, f.others));
	// (What another output is given of PCM changes nothing of what this one is given. DSD over PCM is noise there.)
	if (f.transport == PathFacts::Transport::Dop && !f.passed_on_to.empty()) {
		std::vector<std::string> names{f.target};
		names.insert(names.end(), f.passed_on_to.begin(), f.passed_on_to.end());
		r.changes.push_back(fact(Phrase::PassedOn, {}, std::move(names)));
	}
	r.unknown.insert(r.unknown.end(), f.unchecked.begin(), f.unchecked.end());
	return r;
}

std::vector<Fact> windows_engine_unchecked(bool effects_off, const std::string& device) {
	std::vector<Fact> all;
	if (!effects_off) all.push_back(fact(Phrase::WindowsEffects, {}, {device}));
	all.push_back(fact(Phrase::WindowsLimiter));
	return all;
}

Fact hardware_volume_said(const PathFacts& f) {
	if (!f.have_hardware_volume || f.transport == PathFacts::Transport::Coded) return {};
	if (f.hardware_muted) return fact(Phrase::OwnControlMuted);
	const auto db = [](double g) { return g > 0 ? 20.0 * std::log10(g) : -200.0; };
	const double low = db(f.hardware_volume_min), high = db(f.hardware_volume_max);
	if (high > -0.05 && low > -0.05) return {};
	return fact(Phrase::OwnControl, {low, high, f.hardware_volume_ours ? 1.0 : 0.0});
}

OutputPath describe_path(const PathFacts& f, const Fact& how) {
	PathFindings r = examine_path(f);
	OutputPath p;
	p.device = f.have_target ? f.target : std::string();
	p.resampled = r.resampled;
	p.system_rate = f.transport == PathFacts::Transport::NativeDsd ? 0 : f.graph_rate;
	// A device that takes float names no integer bits to bring the audio to: float keeps what it
	// keeps of any audio, and a reduction in front of it would only put noise where it keeps detail.
	const bool takes_float = f.device_format.starts_with("F");
	p.device_bits = f.transport == PathFacts::Transport::Pcm && f.have_device_format && !f.device_is_dsd && !takes_float ? f.device_bits : 0;
	p.unchanged = r.changes.empty();
	p.changes = (unsigned)r.changes.size();
	p.verified = r.changes.empty() && r.unknown.empty();
	p.exact = p.verified && !(f.transport == PathFacts::Transport::Pcm && floating_pcm(f.stream.pcm));
	p.own_gain = f.own_gain;
	p.system_gain = (f.have_stream_volume ? f.stream_muted ? 0.0 : f.stream_volume_min : 1.0) * (f.have_device_volume ? f.device_muted ? 0.0 : f.device_volume_min : 1.0);
	p.shaped = f.own_shaped && f.own_bits != 0 && f.own_gain > 0.0 && (!is_unity(f.own_gain) || f.own_reduces);

	switch (f.transport) {
	case PathFacts::Transport::NativeDsd: p.way.head = fact(Phrase::NativeDsd, {}, {p.device, f.dsd_layout}); break;
	case PathFacts::Transport::Dop: p.way.head = fact(Phrase::Dop, {(double)f.stream.rate}, {p.device}); break;
	case PathFacts::Transport::Coded:
		// Nothing is decoded here: what the receiver makes of it is the receiver's.
		p.way.head = fact(Phrase::CodedStream, {p.verified ? 1.0 : 0.0}, {p.device, coding_name(f.stream.coding), f.stream.objects ? objects_name(f.stream.coding) : ""});
		break;
	case PathFacts::Transport::Pcm:
		// Decoded lossy audio is float and has no "bits of the file" to preserve; say what holds.
		p.way.head = !p.verified ? fact(Phrase::PcmTo, {(double)f.stream.rate}, {p.device})
		                         : fact(floating_pcm(f.stream.pcm) ? Phrase::Unprocessed : Phrase::BitPerfect, {(double)f.stream.rate}, {p.device, f.device_format});
		break;
	}
	p.way.changes = std::move(r.changes);
	p.way.unknown = std::move(r.unknown);
	p.way.how = how;
	p.way.then = hardware_volume_said(f);
	p.text = in_english(p.way);
	return p;
}

bool dop_for_another(const PathFacts& f) { return !f.dop_for.empty() && f.have_target && f.target_id != f.dop_for; }

std::string dop_blocker(const PathFacts& f, bool trust_virtual, bool* final_answer) {
	if (final_answer) *final_answer = false;
	PathFacts dop = f;
	dop.transport = PathFacts::Transport::Dop;
	if (trust_virtual && dop.have_target && !dop.bluetooth) {
		dop.hardware = true;
		if (!dop.have_device_volume) {   // a virtual sink has no device volume to speak of
			dop.have_device_volume = true;
			dop.device_volume_min = dop.device_volume_max = 1.0;
			dop.device_muted = false;
		}
	}
	PathFindings r = examine_path(dop);
	if (f.dop_tied && f.dop_for.empty()) r.unknown.push_back("which output it is allowed for");
	// With everything checked the answer stands. While checks are still open, a change seen now may
	// belong to the sound system settling (the rate of a device that is just being reopened).
	if (final_answer) *final_answer = r.unknown.empty();
	if (!r.changes.empty()) return joined(r.changes, "; ");
	if (!r.unknown.empty()) return "could not check " + joined(r.unknown, ", ");
	return {};
}

}  // namespace arietta
