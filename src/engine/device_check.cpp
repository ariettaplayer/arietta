// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/device_check.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <memory>
#include <sstream>
#include <thread>

namespace arietta {

namespace {

std::string trimmed(const std::string& s) {
	const size_t a = s.find_first_not_of(" \t\r\n");
	if (a == std::string::npos) return {};
	return s.substr(a, s.find_last_not_of(" \t\r\n") - a + 1);
}

std::string hz(uint32_t rate) {
	char text[32];
	std::snprintf(text, sizeof text, "%u Hz", rate);
	return text;
}

double seconds_since(std::chrono::steady_clock::time_point t) {
	return std::chrono::duration<double>(std::chrono::steady_clock::now() - t).count();
}

AudioFormat pcm_format(unsigned bits, uint32_t rate, uint32_t channels, const ChannelLayout& layout = {}) {
	AudioFormat f;
	f.kind = SampleKind::PCM;
	f.pcm = bits == 16 ? PcmFormat::S16 : PcmFormat::S32;
	f.bits = bits;
	f.rate = rate;
	f.channels = channels;
	f.layout = layout;
	return f;
}

AudioFormat dsd_format(uint32_t rate) {
	AudioFormat f;
	f.kind = SampleKind::DSD;
	f.bits = 1;
	f.rate = rate;
	f.channels = 2;
	return f;
}

bool has(const std::vector<uint32_t>& v, uint32_t x) { return std::find(v.begin(), v.end(), x) != v.end(); }

// The slope of `ys` over `xs` (least squares): how many seconds of audio the device took per
// second of the clock. The counts move in steps (a device takes audio by the buffer), so the
// line through all of them says more than its two ends.
double slope(const std::vector<double>& xs, const std::vector<double>& ys) {
	const size_t n = xs.size();
	if (n < 3) return 0;
	double mx = 0, my = 0;
	for (size_t i = 0; i < n; ++i) mx += xs[i], my += ys[i];
	mx /= n;
	my /= n;
	double sxy = 0, sxx = 0;
	for (size_t i = 0; i < n; ++i) sxy += (xs[i] - mx) * (ys[i] - my), sxx += (xs[i] - mx) * (xs[i] - mx);
	return sxx > 0 ? sxy / sxx : 0;
}

// One format: open, silence until the device has taken `seconds` of it, look meanwhile, close.
CheckResult try_one(Output& out, const CheckTry& t, const std::string& kernel_device, const CheckOptions& options, const std::atomic<bool>& stop) {
	CheckResult r;
	r.tried = t;
	std::string error;
	if (!out.open(t.format, &error)) {
		r.error = error.empty() ? "refused, without a reason" : error;
		return r;
	}
	r.opened = true;
	const double bps = out.bytes_per_second();
	const size_t frame = std::max<size_t>(1, t.format.frame_bytes());
	const size_t chunk = std::max<size_t>(frame, size_t(bps * 0.02) / frame * frame);
	const std::vector<uint8_t> silence(chunk, t.format.silence_byte());
	const auto start = std::chrono::steady_clock::now();
	std::vector<double> times, played;
	double began = -1;                       // when the device first took something
	bool looked = false;
	// A lead-in of silence (an HDMI receiver) comes before the first count; a sound system takes
	// a moment to start.
	const double give_up = 4.0 + std::max(0.0, options.output.lead_in) + options.seconds;
	while (!stop) {
		const double now = seconds_since(start);
		if (now > give_up) {
			if (began < 0) r.error = "the device took nothing in " + std::to_string(int(give_up)) + " seconds";
			break;
		}
		if (out.failed()) {
			r.error = out.last_error();
			break;
		}
		const uint64_t written = out.written_bytes(), taken = out.played_bytes();
		// About half a second queued, and never ahead of real time by more than that: a device
		// without a clock (a file) would otherwise be given as much as the computer can write.
		if (double(written - std::min(written, taken)) < 0.4 * bps && double(written) < (now + 0.5) * bps) {
			if (!out.write(silence.data(), silence.size(), stop)) {
				if (!stop) r.error = out.failed() ? out.last_error() : "the device took no more";
				break;
			}
		} else {
			std::this_thread::sleep_for(std::chrono::milliseconds(4));
		}
		if (taken > 0 && began < 0) began = now;
		if (began >= 0 && now - began > 0.15) {   // the first moments after a start are uneven
			times.push_back(now);
			played.push_back(double(taken) / bps);
		}
		if (!looked && began >= 0 && now - began > options.seconds / 2) {
			looked = true;
			r.path = out.path();
			if (!kernel_device.empty()) r.kernel = parse_hw_params(kernel_params_now(kernel_device));
		}
		if (began >= 0 && now - began >= options.seconds + 0.15) break;
	}
	if (!looked) r.path = out.path();
	if (times.size() >= 20 && times.back() - times.front() >= 0.5) r.clock = slope(times, played);
	out.discard();
	out.close();
	return r;
}

}  // namespace

KernelView parse_hw_params(const std::string& text) {
	KernelView k;
	std::istringstream in(text);
	std::string line;
	while (std::getline(in, line)) {
		const size_t colon = line.find(':');
		if (colon == std::string::npos) continue;
		const std::string key = trimmed(line.substr(0, colon)), value = trimmed(line.substr(colon + 1));
		const unsigned long number = std::strtoul(value.c_str(), nullptr, 10);
		if (key == "format") k.format = value;
		else if (key == "rate") k.rate = uint32_t(number);
		else if (key == "channels") k.channels = unsigned(number);
		else if (key == "period_size") k.period = number;
		else if (key == "buffer_size") k.buffer = number;
	}
	k.known = !k.format.empty() && k.rate > 0;
	return k;
}

namespace {

const DeviceLayout* most_channels(const DeviceCaps& caps) {
	const DeviceLayout* most = nullptr;
	for (const DeviceLayout& l : caps.layouts)
		if (!most || l.channels > most->channels) most = &l;
	return most;
}

}  // namespace

CheckPair check_pair(const DeviceCaps& caps) {
	CheckPair pair;
	if (caps.channels && caps.channels < 2) pair.channels = caps.channels;
	else if (!caps.layouts.empty() && std::none_of(caps.layouts.begin(), caps.layouts.end(), [](const DeviceLayout& l) { return l.channels == 2; })) {
		const DeviceLayout* most = most_channels(caps);
		pair.channels = most->channels;
		pair.layout = most->speakers;
	}
	return pair;
}

std::vector<CheckTry> check_tries(const DeviceCaps& caps, const CheckOptions& options) {
	std::vector<CheckTry> tries;
	if (caps.rates.empty()) return tries;
	// Two channels where it takes two; a device that takes fewer or only more is tried as it is.
	const CheckPair two = check_pair(caps);
	const uint32_t pair = two.channels;
	const ChannelLayout pair_layout = two.layout;
	const DeviceLayout* most = most_channels(caps);
	const unsigned bits = caps.max_bits && caps.max_bits < 24 ? caps.max_bits : 24;
	for (uint32_t rate : caps.rates) tries.push_back({pcm_format(bits, rate, pair, pair_layout)});
	if (bits > 16)
		for (uint32_t rate : {44100u, 48000u})
			if (has(caps.rates, rate)) tries.push_back({pcm_format(16, rate, pair, pair_layout)});
	if (most && most->channels > pair) {
		const uint32_t rate = has(caps.rates, 48000) ? 48000 : has(caps.rates, 44100) ? 44100 : caps.rates.front();
		tries.push_back({pcm_format(bits, rate, most->channels, most->speakers)});
	}
	if (options.dsd)
		for (uint32_t rate : caps.dsd_rates) tries.push_back({dsd_format(rate)});
	if (options.dop)
		for (uint32_t rate : {2822400u, 3072000u, 5644800u, 6144000u, 11289600u, 12288000u})
			if (has(caps.rates, rate / 16)) tries.push_back({dsd_format(rate), true});
	return tries;
}

std::vector<std::string> judge(const CheckResult& r, bool direct) {
	std::vector<std::string> out;
	const AudioFormat& f = r.tried.format;
	if (!r.opened) {
		out.push_back("the device says it takes this, and it was refused");
		return out;
	}
	if (!r.error.empty()) out.push_back("it opened, then: " + r.error);
	const KernelView& k = r.kernel;
	if (k.known) {
		const bool dsd_word = k.format.rfind("DSD_", 0) == 0;
		uint32_t expected = 0;
		if (f.kind == SampleKind::DSD && r.tried.dop) {
			expected = f.rate / 16;
			if (dsd_word) out.push_back("DSD over PCM, and the card was set to " + k.format + ", a DSD format");
		} else if (f.kind == SampleKind::DSD) {
			if (!dsd_word) out.push_back("native DSD, and the card was set to " + k.format + ", which is not a DSD format");
			else expected = f.rate / (k.format.rfind("DSD_U8", 0) == 0 ? 8 : k.format.rfind("DSD_U16", 0) == 0 ? 16 : 32);
		} else {
			if (dsd_word) out.push_back("PCM, and the card was set to " + k.format + ", a DSD format");
			expected = direct ? f.rate : r.path.resampled ? r.path.system_rate : f.rate;
		}
		if (expected && k.rate != expected) out.push_back("the card runs at " + hz(k.rate) + ", not at " + hz(expected) + " as it was asked");
		if (direct && k.channels && k.channels != f.channels)
			out.push_back("the card was set to " + std::to_string(k.channels) + " channels, not " + std::to_string(f.channels));
	}
	if (r.clock > 0 && std::abs(r.clock - 1.0) > 0.02) {
		char text[160];
		std::snprintf(text, sizeof text, "the device took the silence at %.3f times the pace asked for: it seems to run at about %.0f Hz", r.clock,
		              (f.kind == SampleKind::DSD ? f.rate / (r.tried.dop ? 16.0 : 1.0) : double(f.rate)) * r.clock);
		out.push_back(text);
	}
	return out;
}

std::string check_words(const CheckResult& r) {
	std::string out = r.tried.format.describe() + (r.tried.dop ? " over PCM" : "") + ": ";
	if (!r.opened) return out + "refused (" + r.error + ")";
	out += r.path.text.empty() ? std::string("opened") : r.path.text;
	if (r.kernel.known) {
		out += " · the card: " + r.kernel.format + ", " + hz(r.kernel.rate) + ", " + std::to_string(r.kernel.channels) + " channels";
		if (r.kernel.period && r.kernel.buffer)
			out += " (period " + std::to_string(r.kernel.period) + ", buffer " + std::to_string(r.kernel.buffer) + " frames)";
	}
	if (r.clock > 0) {
		char text[48];
		std::snprintf(text, sizeof text, " · pace %.3f", r.clock);
		out += text;
	}
	return out;
}

std::vector<CheckResult> check_device(Route route, const std::string& id, const CheckOptions& options,
                                      const std::function<void(const std::string&)>& say, const std::atomic<bool>& stop) {
	std::vector<CheckResult> results;
	std::string why;
	DeviceCaps caps;
	bool listed = false;
	for (DeviceCaps& c : list_outputs(route, &why))
		if (id.empty() ? c.is_default : c.id == id) {
			caps = std::move(c);
			listed = true;
		}
	const bool direct = route != Route::Shared;   // the device alone: ALSA, WASAPI exclusive, an ASIO® driver
	std::unique_ptr<Output> out = open_output(route, id, options.output, &why);
	if (!out) {
		say("No such output here: " + why);
		return results;
	}
	if (!listed || (caps.rates.empty() && caps.dsd_rates.empty())) {
		// Not among the outputs listed (a device given by an ALSA name of its own), or listed by
		// its name alone (an ASIO® driver, which is not loaded to be listed): it is asked.
		caps = out->capabilities();
		if (caps.name.empty()) caps.name = id;
	}
	say("The output: " + (caps.name.empty() ? (id.empty() ? std::string("the default") : id) : caps.name) + " (" + route_words(route) + ")");
	const std::vector<CheckTry> tries = check_tries(caps, options);
	if (tries.empty()) {
		say(caps.refused_all ? "It refused every format it was asked for (its report says which, and what it answered): nothing was tried."
		    : listed ? "It says nothing of the rates it takes (in use by another program?): nothing was tried."
		           : "It is not among the outputs listed now, and says nothing of itself: nothing was tried.");
		return results;
	}
	if (!caps.dsd_rates.empty() && !options.dsd) say("It names native DSD rates; they are tried only when asked for.");
	const std::string kernel = kernel_device_of(route, id.empty() ? caps.id : id);
	say("Trying " + std::to_string(tries.size()) + " formats, digital silence in each, about " + std::to_string(int(std::ceil(tries.size() * (options.seconds + 0.8)))) +
	    " seconds" + (kernel.empty() ? std::string(".") : ", watching the kernel's " + kernel + "."));
	return run_check_tries(
	    std::move(out), tries, kernel, direct, options, [&](const OutputOptions& o, std::string* why_not) { return open_output(route, id, o, why_not); }, say, stop);
}

std::vector<CheckResult> run_check_tries(std::unique_ptr<Output> out, const std::vector<CheckTry>& tries, const std::string& kernel, bool direct,
                                         const CheckOptions& options, const OpenForDop& open_dop, const std::function<void(const std::string&)>& say,
                                         const std::atomic<bool>& stop) {
	std::vector<CheckResult> results;
	// DSD over PCM needs an output that is allowed it; the others one that is not.
	bool dop_part = false;
	std::string no_dop;      // why the output could not be opened for it
	for (const CheckTry& t : tries) {
		if (stop) break;
		if (t.dop && !dop_part) {
			dop_part = true;
			out.reset();     // gives the card back before the next one asks for it
			OutputOptions dop = options.output;
			dop.allow_dop = true;
			dop.dop_only = true;
			std::string why;
			out = open_dop(dop, &why);
			if (!out) {
				no_dop = "the output could not be opened for DSD over PCM: " + (why.empty() ? std::string("without a reason") : why);
				say("DSD over PCM could not be tried: " + no_dop.substr(no_dop.find(": ") + 2));
			}
		}
		// Each of its tries refused, with the reason: the summary said "as asked" without them.
		if (t.dop && !out) {
			CheckResult r;
			r.tried = t;
			r.error = no_dop;
			say(check_words(r));
			results.push_back(std::move(r));
			continue;
		}
		CheckResult r = try_one(*out, t, kernel, options, stop);
		r.findings = judge(r, direct);
		say(check_words(r));
		for (const std::string& f : r.findings) say("    ! " + f);
		results.push_back(std::move(r));
	}
	out.reset();
	size_t refused = 0, odd = 0;
	for (const CheckResult& r : results) {
		if (!r.opened) ++refused;
		else if (!r.findings.empty()) ++odd;
	}
	char text[200];
	std::snprintf(text, sizeof text, "%zu tried: %zu as asked, %zu with something to look at, %zu refused%s", results.size(), results.size() - refused - odd, odd, refused,
	              stop ? " (stopped before the end)" : "");
	say(text);
	return results;
}

}  // namespace arietta
