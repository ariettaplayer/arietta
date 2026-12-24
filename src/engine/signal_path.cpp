// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/signal_path.h"

#include <cmath>
#include <cstdio>

namespace arietta {

namespace {

std::string khz(uint32_t rate) {
	char buf[32];
	std::snprintf(buf, sizeof buf, "%.1f kHz", rate / 1000.0);
	return buf;
}

// "-12.0 dB" for a linear volume factor.
std::string decibels(double factor) {
	if (!(factor > 0)) return "silent";
	char buf[32];
	std::snprintf(buf, sizeof buf, "%+.1f dB", 20.0 * std::log10(factor));
	return buf;
}

bool is_unity(double v) { return std::fabs(v - 1.0) < 1e-4; }

std::string volume_text(double lowest, double highest) {
	if (is_unity(lowest) && !is_unity(highest)) return decibels(highest);
	if (std::fabs(lowest - highest) < 1e-4 || is_unity(highest)) return decibels(lowest);
	return decibels(lowest) + " to " + decibels(highest);
}

std::string join(const std::vector<std::string>& parts, const char* separator) {
	std::string out;
	for (const std::string& p : parts) {
		if (!out.empty()) out += separator;
		out += p;
	}
	return out;
}

}  // namespace

PathFindings examine_path(const PathFacts& f) {
	PathFindings r;
	const bool native_dsd = f.transport == PathFacts::Transport::NativeDsd;

	// Which node the stream ends up in.
	if (!f.have_target) {
		r.unknown.push_back("the output device");
	} else if (f.bluetooth) {
		r.changes.push_back("it goes out over Bluetooth, which compresses it");
	} else if (!f.hardware) {
		r.changes.push_back("\"" + f.target + "\" is not a sound device but a filter or virtual output");
	}

	if (native_dsd) {
		// The sound system links DSD exclusively and passes it through: no rate, volume or mixing to
		// check. Only the device's own format can confirm it.
		if (f.have_device_format && !f.device_is_dsd) r.changes.push_back("the device was not opened for DSD");
		if (f.have_target && !f.have_device_format) r.unknown.push_back("the device format");
		return r;
	}

	if (dop_for_another(f)) r.changes.push_back("it is allowed for another output, not for \"" + f.target + "\"");

	// The rate of the sound system and of the device.
	if (f.graph_rate == 0) {
		r.unknown.push_back("the rate of the sound system");
	} else if (f.graph_rate != f.stream.rate) {
		r.changes.push_back("resampled by the sound system, " + khz(f.stream.rate) + " to " + khz(f.graph_rate));
		r.resampled = true;
	}
	// Two clocks of one rate are never quite of one rate: no other rate to ask for helps here.
	if (!f.clock_of.empty()) r.changes.push_back("resampled by the sound system to follow the clock of \"" + f.clock_of + "\"");
	else if (f.clock_open) r.unknown.push_back("whose clock the device follows");
	if (f.have_target) {
		if (!f.have_device_format) {
			r.unknown.push_back("the device format");
		} else if (f.device_is_dsd) {
			r.changes.push_back("the device is open for DSD, not for PCM");
		} else {
			if (f.device_rate == 0) {
				// It says a format without a rate (a filter or a relay in front of a device does):
				// nothing follows from that. For a sound device the rate is then still to be known.
				if (f.hardware) r.unknown.push_back("the rate of the device");
			} else if (f.device_rate != f.stream.rate && !r.resampled) {
				r.changes.push_back("the device runs at " + khz(f.device_rate) + ", so its driver resamples");
				r.resampled = true;
			}
			if (!floating_pcm(f.stream.pcm) && f.device_bits < f.stream.bits)
				r.changes.push_back("the device format " + f.device_format + " carries " + std::to_string(f.device_bits) + " of the " +
				                    std::to_string(f.stream.bits) + " bits");
			if (f.device_channels > f.stream.channels) {
				// Extra speakers may simply be silent after a move. The counts alone cannot prove mixing.
				r.changes.push_back(std::to_string(f.stream.channels) + " channels sent to a " + std::to_string(f.device_channels) + "-channel output");
			} else if (f.device_channels != 0 && f.device_channels < f.stream.channels) {
				r.changes.push_back(std::to_string(f.stream.channels) + " channels are mixed to " + std::to_string(f.device_channels));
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
					r.changes.push_back("the audio is for " + layout_name(f.stream.speakers(), f.stream.channels) + ", the device has " +
					                    layout_name(f.device_layout, f.device_channels) + ": the sound system mixes the channels");
			}
		}
	}
	// The sound system mixes in 32-bit float, which holds 24 bits exactly.
	if (!f.no_mixer && f.stream.pcm == PcmFormat::S32 && f.stream.bits > 24) r.changes.push_back("the sound system keeps 24 of the 32 bits");

	// Our own volume stage: wanted by the listener, but it does change the samples.
	if (f.own_gain <= 0.0) {
		r.changes.push_back("muted by Arietta");
	} else if (!is_unity(f.own_gain)) {
		r.changes.push_back("volume " + decibels(f.own_gain) + " by Arietta" +
		                    (f.own_bits != 0 && f.own_bits <= 24 ? (f.own_shaped ? ", with noise-shaped dither to " : ", with dither to ") + std::to_string(f.own_bits) + " bits" : ""));
	} else if (f.own_bits != 0 && f.own_reduces) {
		r.changes.push_back("reduced to " + std::to_string(f.own_bits) + (f.own_shaped ? " bits with noise-shaped dither by Arietta" : " bits with dither by Arietta"));
	} else if (f.own_bits != 0) {
		r.changes.push_back("volume gliding back to full");      // for a few milliseconds after it was set to full
	}

	// Volume on our stream, and volume the sound system applies for the device.
	if (!f.have_stream_volume) {
		r.unknown.push_back("the stream volume");
	} else {
		if (f.stream_muted) r.changes.push_back("the stream is muted");
		if (!is_unity(f.stream_volume_min) || !is_unity(f.stream_volume_max))
			r.changes.push_back("stream volume " + volume_text(f.stream_volume_min, f.stream_volume_max));
	}
	if (f.have_device_volume) {
		if (f.device_muted) r.changes.push_back("the device is muted in software");
		if (!is_unity(f.device_volume_min) || !is_unity(f.device_volume_max))
			r.changes.push_back("device volume " + volume_text(f.device_volume_min, f.device_volume_max) + " applied in software");
	} else if (f.have_target && f.hardware) {
		r.unknown.push_back("the device volume");
	}

	// Anything else playing into the same device is mixed with our audio.
	if (!f.others.empty()) r.changes.push_back("shared with " + join(f.others, ", "));
	r.unknown.insert(r.unknown.end(), f.unchecked.begin(), f.unchecked.end());
	return r;
}

std::vector<std::string> windows_engine_unchecked(bool effects_off, const std::string& device) {
	std::vector<std::string> all;
	if (!effects_off) all.push_back("Windows' sound effects for " + device);
	all.push_back("what Windows' audio engine does to the loudest samples (its limiter)");
	return all;
}

std::string hardware_volume_words(const PathFacts& f) {
	if (!f.have_hardware_volume || f.transport == PathFacts::Transport::Coded) return {};
	if (f.hardware_muted) return "the device's own volume control is muted";
	const auto db = [](double g) { return g > 0 ? 20.0 * std::log10(g) : -200.0; };
	const double low = db(f.hardware_volume_min), high = db(f.hardware_volume_max);
	if (high > -0.05 && low > -0.05) return {};
	char said[96];
	if (high - low < 0.05) std::snprintf(said, sizeof said, "the device's own volume control at %.1f dB", high);
	else std::snprintf(said, sizeof said, "the device's own volume control at %.1f to %.1f dB", low, high);
	return f.hardware_volume_ours ? std::string(said) + ", set there by Arietta for DSD" : std::string(said);
}

OutputPath describe_path(const PathFacts& f, const std::string& way) {
	const PathFindings r = examine_path(f);
	OutputPath p;
	p.device = f.have_target ? f.target : std::string();
	p.resampled = r.resampled;
	p.system_rate = f.transport == PathFacts::Transport::NativeDsd ? 0 : f.graph_rate;
	// A device that takes float names no integer bits to bring the audio to: float keeps what it
	// keeps of any audio, and a reduction in front of it would only put noise where it keeps detail.
	const bool takes_float = f.device_format.starts_with("F");
	p.device_bits = f.transport == PathFacts::Transport::Pcm && f.have_device_format && !f.device_is_dsd && !takes_float ? f.device_bits : 0;
	p.unchanged = r.changes.empty();
	p.verified = r.changes.empty() && r.unknown.empty();
	p.exact = p.verified && !(f.transport == PathFacts::Transport::Pcm && floating_pcm(f.stream.pcm));
	p.own_gain = f.own_gain;
	p.shaped = f.own_shaped && f.own_bits != 0 && f.own_gain > 0.0 && (!is_unity(f.own_gain) || f.own_reduces);

	const std::string to = f.have_target ? " to " + f.target : std::string();
	std::string what;
	switch (f.transport) {
	case PathFacts::Transport::NativeDsd:
		what = "native DSD" + (f.dsd_layout.empty() ? std::string() : " (" + f.dsd_layout + ")") + to;
		break;
	case PathFacts::Transport::Dop:
		what = "DSD over PCM (DoP, " + khz(f.stream.rate) + ")" + to;
		break;
	case PathFacts::Transport::Coded:
		// Nothing is decoded here: what the receiver makes of it is the receiver's.
		what = std::string(coding_name(f.stream.coding)) + " stream" + (f.stream.objects ? std::string(" with ") + objects_name(f.stream.coding) : "") + to +
		       (p.verified ? ", as the file has it, for the receiver to decode" : "");
		break;
	case PathFacts::Transport::Pcm:
		if (p.verified) {
			// Decoded lossy audio is float and has no "bits of the file" to preserve; say what holds.
			what = (floating_pcm(f.stream.pcm) ? "unprocessed" : "bit-perfect") + to + " (" + khz(f.stream.rate) +
			       (f.device_format.empty() ? std::string() : ", " + f.device_format) + ")";
		} else {
			what = khz(f.stream.rate) + to;
		}
		break;
	}
	if (!r.changes.empty()) {
		p.text = what + "; not bit-perfect: " + join(r.changes, "; ");
		if (!r.unknown.empty()) p.text += "; not checked yet: " + join(r.unknown, ", ");
	} else if (!r.unknown.empty()) {
		p.text = what + "; not checked yet: " + join(r.unknown, ", ");
	} else {
		p.text = what;
	}
	if (!way.empty()) p.text += " (" + way + ")";
	if (const std::string hw = hardware_volume_words(f); !hw.empty()) p.text += "; then " + hw;
	return p;
}

bool dop_for_another(const PathFacts& f) { return !f.dop_for.empty() && f.have_target && f.target_id != f.dop_for; }

std::string dop_blocker(const PathFacts& f, bool trust_virtual, bool* final_answer) {
	if (final_answer) *final_answer = false;
	PathFacts pcm = f;
	pcm.transport = PathFacts::Transport::Pcm;
	if (trust_virtual && pcm.have_target && !pcm.bluetooth) {
		pcm.hardware = true;
		if (!pcm.have_device_volume) {   // a virtual sink has no device volume to speak of
			pcm.have_device_volume = true;
			pcm.device_volume_min = pcm.device_volume_max = 1.0;
			pcm.device_muted = false;
		}
	}
	const PathFindings r = examine_path(pcm);
	// With everything checked the answer stands. While checks are still open, a change seen now may
	// belong to the sound system settling (the rate of a device that is just being reopened).
	if (final_answer) *final_answer = r.unknown.empty();
	if (!r.changes.empty()) return join(r.changes, "; ");
	if (!r.unknown.empty()) return "could not check " + join(r.unknown, ", ");
	return {};
}

}  // namespace arietta
