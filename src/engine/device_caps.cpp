// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/device_caps.h"

#include <algorithm>
#include <bit>
#include <cmath>

#include "engine/bitstream.h"   // coded_format()
#include "engine/numbers.h"
#include "engine/processor.h"   // significant_bits()
#include "engine/source.h"      // CodedStream

namespace arietta {

uint32_t best_rate(uint32_t source_rate, const std::vector<uint32_t>& rates) {
	if (rates.empty()) return 0;
	uint32_t above = 0, highest = 0;
	for (uint32_t r : rates) {
		if (r == source_rate) return r;
		if (r > source_rate && (above == 0 || r < above)) above = r;
		highest = std::max(highest, r);
	}
	return above ? above : highest;
}

uint32_t upsample_target(uint32_t source_rate, const std::vector<uint32_t>& rates, const UpsampleTo& to) {
	if (source_rate == 0) return 0;
	if (to.exactly_hz != 0)
		return to.exactly_hz > source_rate && std::find(rates.begin(), rates.end(), to.exactly_hz) != rates.end() ? to.exactly_hz : 0;
	const uint64_t times = to.times >= 2 && to.times <= 16 ? to.times : 16;
	uint32_t best = 0;
	for (const uint32_t r : rates) {
		if (r <= source_rate || (uint64_t)r > (uint64_t)source_rate * times || (to.highest_hz != 0 && r > to.highest_hz)) continue;
		const bool doubled = r % source_rate == 0 && std::has_single_bit(r / source_rate);
		if (doubled || to.any_rate) best = std::max(best, r);
	}
	return best;
}

bool parse_upsample_to(const std::string& text, UpsampleTo& to) {
	UpsampleTo got;
	std::string what = text;
	const auto rate_of = [](std::string t, uint32_t& hz) {
		double scale = 1;
		if (!t.empty() && (t.back() == 'k' || t.back() == 'K')) {
			t.pop_back();
			scale = 1000;
		}
		size_t used = 0;
		const double value = parse_number(t, 0, &used);
		if (t.empty() || used != t.size() || value * scale < 8000 || value * scale > 10'000'000) return false;
		hz = (uint32_t)std::lround(value * scale);
		return true;
	};
	if (what.starts_with("=")) {
		if (!rate_of(what.substr(1), got.exactly_hz)) return false;
		to = got;
		return true;
	}
	if (what.ends_with(",any")) {
		got.any_rate = true;
		what.resize(what.size() - 4);
	}
	if (what == "highest") {
	} else if (what == "2x" || what == "4x" || what == "8x" || what == "16x") {
		got.times = (unsigned)std::stoul(what);
	} else if (!rate_of(what, got.highest_hz)) {
		return false;
	}
	to = got;
	return true;
}

std::string upsample_to_text(const UpsampleTo& to) {
	const auto rate = [](uint32_t hz) { return plain_number(hz / 1000.0, 3) + "k"; };
	if (to.exactly_hz != 0) return "=" + rate(to.exactly_hz);
	const std::string limit = to.times >= 2 && to.times <= 16 && std::has_single_bit(to.times) ? std::to_string(to.times) + "x"
	                          : to.highest_hz != 0                                             ? rate(to.highest_hz)
	                                                                                          : "highest";
	return to.any_rate ? limit + ",any" : limit;
}

unsigned least_bits(const AudioFormat& pcm, bool float_to_16) {
	if (pcm.pcm == PcmFormat::S16) return 16;
	if (floating_pcm(pcm.pcm)) return float_to_16 ? 16 : 24;
	return pcm.bits > 24 ? 32 : 24;
}

bool DeviceCaps::refuses(unsigned bits, uint32_t channels_, uint32_t rate) const {
	return std::any_of(refusals.begin(), refusals.end(), [&](const Refusal& r) { return r.channels == channels_ && r.rate == rate && r.bits <= bits; });
}

DeviceCaps DeviceCaps::for_audio(unsigned bits, uint32_t channels_) const {
	DeviceCaps left = *this;
	for (unsigned b = bits; b >= 16; b -= 8) {
		left.rates.clear();
		for (const uint32_t r : rates)
			if (!refuses(b, channels_, r)) left.rates.push_back(r);
		if (left.rates.empty()) continue;
		if (b < bits) left.max_bits = b;
		break;
	}
	return left;
}

bool takes_as_it_is(const DeviceCaps& device, const AudioFormat& audio) {
	if (audio.kind == SampleKind::Coded || (audio.kind == SampleKind::PCM && floating_pcm(audio.pcm))) return false;
	if (fit_layout(audio, device).how == LayoutPlan::How::NoFit || (device.channels != 0 && device.layouts.empty() && audio.channels > device.channels)) return false;
	const auto has = [&](const std::vector<uint32_t>& rates) { return std::find(rates.begin(), rates.end(), audio.rate) != rates.end(); };
	if (audio.kind == SampleKind::DSD) return has(device.dsd_rates);
	if (device.max_bits != 0 && audio.bits > device.max_bits) return false;
	const DeviceCaps fits = device.for_audio(audio.bits, audio.channels);
	return has(fits.rates) && (fits.max_bits == 0 || audio.bits <= fits.max_bits);
}

PlaybackPlan plan_playback(const AudioFormat& source, const DeviceCaps& caps) {
	PlaybackPlan plan;
	uint32_t pcm_rate = source.rate;
	unsigned pcm_bits = 0;
	if (source.kind == SampleKind::DSD) {
		if (std::find(caps.dsd_rates.begin(), caps.dsd_rates.end(), source.rate) != caps.dsd_rates.end()) {
			plan.native_dsd = true;
			return plan;
		}
		if (caps.rates.empty()) return plan;
		// The converter makes rates of DSD rate / 16, / 32, ...; it prefers the highest up to 192 kHz.
		// Take the highest of those the device has. If it has none, convert as usual and resample.
		uint32_t usual = source.rate / 16;
		const uint32_t most = caps.most_from_dsd ? std::min<uint32_t>(caps.most_from_dsd, 192000) : 192000;
		while (usual > most && usual % 2 == 0) usual /= 2;
		for (uint32_t r = usual; r >= 32000 && plan.dsd_pcm_rate == 0; r /= 2) {
			if (std::find(caps.rates.begin(), caps.rates.end(), r) != caps.rates.end()) plan.dsd_pcm_rate = r;
			if (r % 2 != 0) break;
		}
		pcm_rate = plan.dsd_pcm_rate ? plan.dsd_pcm_rate : usual;
		pcm_bits = 24;   // the converter's output is float
	} else {
		pcm_bits = significant_bits(source);
	}
	const uint32_t rate = best_rate(pcm_rate, caps.rates);
	if (rate != 0 && rate != pcm_rate) {
		plan.rate = rate;
		pcm_bits = std::max(pcm_bits, 24u);        // the resampler's output is float: known here, the output is not opened a second time for it
	}
	if (caps.max_bits != 0 && caps.max_bits < pcm_bits) plan.bits = caps.max_bits;
	return plan;
}

namespace {

// Tries to seat every channel of `wanted` on a loudspeaker of `device`. Fills the plan and returns
// true if each one found its place.
bool seat(const ChannelLayout& wanted, uint32_t channels, const DeviceLayout& device, LayoutPlan& plan) {
	plan.channels = device.channels;
	plan.layout = device.speakers;
	plan.source.fill(-1);
	uint32_t seated = 0;
	for (uint32_t d = 0; d < device.channels && d < kMaxChannels; ++d)
		for (uint32_t s = 0; s < channels; ++s)
			if (wanted[s] != Channel::Unknown && wanted[s] == device.speakers[d]) {
				plan.source[d] = (int8_t)s;
				++seated;
				break;
			}
	return seated == channels;
}

bool in_order(const LayoutPlan& plan, uint32_t channels) {
	if (plan.channels != channels) return false;
	for (uint32_t d = 0; d < channels; ++d)
		if (plan.source[d] != (int8_t)d) return false;
	return true;
}

}  // namespace

LayoutPlan fit_layout(const AudioFormat& audio, const DeviceCaps& caps) {
	const uint32_t n = audio.channels;
	const ChannelLayout wanted = audio.speakers();
	LayoutPlan plan;
	plan.channels = n;
	plan.layout = wanted;
	for (uint32_t i = 0; i < kMaxChannels; ++i) plan.source[i] = i < n ? (int8_t)i : (int8_t)-1;
	if (caps.layouts.empty() || n == 0 || n > kMaxChannels) return plan;

	bool renamed_ok = false;
	const ChannelLayout renamed = with_other_surrounds(wanted, n, &renamed_ok);
	// The fewest channels that hold the audio win; among those, the audio's own names before renamed ones.
	std::vector<const DeviceLayout*> by_size;
	for (const DeviceLayout& d : caps.layouts)
		if (d.channels >= n && d.channels <= kMaxChannels) by_size.push_back(&d);
	std::stable_sort(by_size.begin(), by_size.end(), [](const DeviceLayout* a, const DeviceLayout* b) { return a->channels < b->channels; });
	for (const DeviceLayout* d : by_size) {
		LayoutPlan p;
		const bool own = seat(wanted, n, *d, p);
		if (!own && !(renamed_ok && seat(renamed, n, *d, p))) continue;
		p.moves = !in_order(p, n);
		if (!p.moves) p.how = own ? LayoutPlan::How::AsIs : LayoutPlan::How::Arranged;
		else p.how = d->channels == n ? LayoutPlan::How::Arranged : LayoutPlan::How::Placed;
		return p;
	}
	// One channel on a device with a left and a right loudspeaker but no single one: both get it.
	if (n == 1)
		for (const DeviceLayout* d : by_size) {
			LayoutPlan p;
			p.channels = d->channels;
			p.layout = d->speakers;
			p.source.fill(-1);
			int found = 0;
			for (uint32_t i = 0; i < d->channels; ++i)
				if (d->speakers[i] == Channel::FL || d->speakers[i] == Channel::FR) {
					p.source[i] = 0;
					++found;
				}
			if (found == 2) {
				p.how = LayoutPlan::How::MonoOnBoth;
				p.moves = true;
				return p;
			}
		}
	// A device that names none of its channels (a studio interface with eight plain outputs). With
	// as many channels as the audio it takes them one by one. With more, one or two channels go to
	// the first ones, as every program does it; where surround channels would land is anybody's guess.
	const auto nameless = [](const DeviceLayout& d) {
		for (uint32_t i = 0; i < d.channels && i < kMaxChannels; ++i)
			if (d.speakers[i] != Channel::Unknown) return false;
		return true;
	};
	for (const DeviceLayout* d : by_size)
		if (d->channels == n && nameless(*d)) return plan;
	if (n <= 2)
		for (const DeviceLayout* d : by_size) {
			if (!nameless(*d)) continue;
			LayoutPlan p;
			p.channels = d->channels;
			p.layout = d->speakers;
			p.source.fill(-1);
			p.source[0] = 0;
			p.source[1] = n == 2 ? 1 : 0;
			p.layout[0] = Channel::FL;                    // by custom; the device itself gives no names
			p.layout[1] = Channel::FR;
			p.how = n == 1 ? LayoutPlan::How::MonoOnBoth : LayoutPlan::How::Placed;
			p.moves = true;
			return p;
		}
	plan.how = LayoutPlan::How::NoFit;
	return plan;
}

bool DeviceCaps::takes_stream(const AudioFormat& coded) const {
	if (coded.kind != SampleKind::Coded || coded.channels == 0) return false;
	// The output must carry the stream's carrier (eight channels at 192 kHz for TrueHD and
	// DTS-HD), as far as it says what it carries, and the receiver must say it decodes it.
	if (channels != 0 && channels < coded.channels) return false;
	if (!rates.empty() && std::find(rates.begin(), rates.end(), coded.rate) == rates.end()) return false;
	// A receiver names DTS with the rates of its core (a track of 96 kHz has its core at 48).
	const uint32_t rate = coded.coding == Coding::Dts ? dts_core_rate(coded.coded_rate) : coded.coded_rate;
	for (const StreamTaken& s : streams)
		if (s.coding == coded.coding && std::find(s.rates.begin(), s.rates.end(), rate) != s.rates.end()) return true;
	return false;
}

bool DeviceCaps::takes_coding(Coding coding) const {
	for (const StreamTaken& s : streams)
		if (s.coding == coding) {
			const bool usual = s.rates.empty() || std::find(s.rates.begin(), s.rates.end(), 48000u) != s.rates.end();
			return takes_stream(coded_format(coding, usual ? 48000 : s.rates.front(), 6, false));
		}
	return false;
}

Coding DeviceCaps::hand_over_as(const CodedStream& coded, const AudioFormat* playing) const {
	if (coded.coding == Coding::None) return Coding::None;
	const auto goes = [&](Coding as) {
		const AudioFormat f = coded_format(as, coded.rate, coded.channels, coded.objects);
		return (playing && playing->kind == SampleKind::Coded && playing->same_stream_format(f)) || takes_stream(f);
	};
	if (goes(coded.coding)) return coded.coding;
	if (coded.coding == Coding::DtsHd && goes(Coding::Dts)) return Coding::Dts;
	return Coding::None;
}

DeviceLayout downmix_target(const AudioFormat& audio, const DeviceCaps& caps) {
	DeviceLayout best;
	bool left_and_right = false;       // an arrangement with a left, a right, and outputs that are no loudspeakers of a kind
	for (const DeviceLayout& d : caps.layouts) {
		if (d.channels == 0 || d.channels > kMaxChannels) continue;
		bool named = true, left = false, right = false;
		for (uint32_t i = 0; i < d.channels; ++i) {
			named = named && d.speakers[i] != Channel::Unknown;
			left = left || d.speakers[i] == Channel::FL;
			right = right || d.speakers[i] == Channel::FR;
		}
		if (named && d.channels < audio.channels && d.channels > best.channels) best = d;
		if (!named && left && right) left_and_right = true;
	}
	// A card of which only a left and a right are known among its outputs (alsa_output.cpp: an
	// interface with several line outputs): left and right, which fit_layout puts on those two;
	// the rest stay silent. (A device that names nothing at all is left as it was: who has wired
	// six loudspeakers to a studio interface gets the six channels one by one from whoever takes
	// them, not a mix nobody asked for.)
	if (best.channels == 0 && left_and_right && audio.channels > 2) best = DeviceLayout{2, {Channel::FL, Channel::FR}};
	return best;
}

}  // namespace arietta
