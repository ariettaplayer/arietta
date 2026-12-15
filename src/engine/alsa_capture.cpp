// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// An ALSA capture device, recorded (capture.h): for the direct way, a digital input the listener
// has cabled to the output (or a card's own loopback). Opened as the direct output opens its
// device: without ALSA's conversions, so that what is recorded is what the input took.
#include "engine/alsa_capture.h"

#include <alsa/asoundlib.h>

#include <algorithm>
#include <cctype>

#include <chrono>
#include <cstring>
#include <thread>

#include "engine/alsa_output.h"
#include "engine/alsa_reserve.h"

namespace arietta {

namespace {

constexpr int kOpenMode = SND_PCM_NONBLOCK | SND_PCM_NO_AUTO_RESAMPLE | SND_PCM_NO_AUTO_CHANNELS | SND_PCM_NO_AUTO_FORMAT;

// One sample of the device's format, as 32 bits.
int32_t sample_of(const uint8_t* p, int format) {
	switch (snd_pcm_format_t(format)) {
	case SND_PCM_FORMAT_S32_LE: return int32_t(uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24);
	case SND_PCM_FORMAT_S24_LE: return int32_t((uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16) << 8);
	case SND_PCM_FORMAT_S24_3LE: return int32_t((uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16) << 8);
	case SND_PCM_FORMAT_S16_LE: return int32_t(uint32_t(uint16_t(p[0] | p[1] << 8)) << 16);
	default: return 0;
	}
}

}  // namespace

AlsaCapture::AlsaCapture(std::string device, std::string name, bool reserve) : device_(std::move(device)), name_(std::move(name)), reserve_(reserve) { alsa_quiet(); }

AlsaCapture::~AlsaCapture() { stop(); }

std::string AlsaCapture::name() const { return name_; }

bool AlsaCapture::start(uint32_t rate, uint32_t channels, const ChannelLayout& layout, double longest, std::string* error) {
	stop();
	const auto fail = [&](const std::string& why) {
		if (pcm_) snd_pcm_close(pcm_);
		pcm_ = nullptr;
		reservation_.reset();
		if (error) *error = name_ + ": " + why;
		return false;
	};
	int err = snd_pcm_open(&pcm_, device_.c_str(), SND_PCM_STREAM_CAPTURE, kOpenMode);
	if (err == -EBUSY && !reserve_) {
		pcm_ = nullptr;
		return fail("in use (by the sound system, through which the output plays: it cannot let go of the card meanwhile)");
	}
	if (err == -EBUSY) {
		// Held by the sound system: asked for, as the direct output asks for its card.
		const int card = alsa_card_of(device_);
		DeviceReservation::Result result = DeviceReservation::Result::NoBus;
		std::string detail;
		if (card >= 0) reservation_ = DeviceReservation::acquire(card, "Arietta", device_, &result, &detail);
		for (int i = 0; err == -EBUSY && reservation_ && i < 40; ++i) {
			std::this_thread::sleep_for(std::chrono::milliseconds(50));
			err = snd_pcm_open(&pcm_, device_.c_str(), SND_PCM_STREAM_CAPTURE, kOpenMode);
		}
		if (err == -EBUSY && !detail.empty()) return fail("in use (" + detail + ")");
	}
	if (err < 0) {
		pcm_ = nullptr;
		return fail(std::string("cannot be opened: ") + snd_strerror(err));
	}
	snd_pcm_hw_params_t* hw;
	snd_pcm_hw_params_alloca(&hw);
	if ((err = snd_pcm_hw_params_any(pcm_, hw)) < 0) return fail(snd_strerror(err));
	snd_pcm_hw_params_set_rate_resample(pcm_, hw, 0);
	if ((err = snd_pcm_hw_params_set_access(pcm_, hw, SND_PCM_ACCESS_RW_INTERLEAVED)) < 0) return fail(std::string("no interleaved reading: ") + snd_strerror(err));
	format_ = SND_PCM_FORMAT_UNKNOWN;
	for (snd_pcm_format_t f : {SND_PCM_FORMAT_S32_LE, SND_PCM_FORMAT_S24_3LE, SND_PCM_FORMAT_S24_LE, SND_PCM_FORMAT_S16_LE})
		if (snd_pcm_hw_params_test_format(pcm_, hw, f) == 0) {
			format_ = f;
			break;
		}
	if (format_ == SND_PCM_FORMAT_UNKNOWN || snd_pcm_hw_params_set_format(pcm_, hw, snd_pcm_format_t(format_)) < 0) return fail("takes none of the formats a recording is made in (S32_LE, S24_3LE, S24_LE, S16_LE)");
	if (snd_pcm_hw_params_set_channels(pcm_, hw, channels) < 0) return fail("does not record " + std::to_string(channels) + " channels");
	if (snd_pcm_hw_params_set_rate(pcm_, hw, rate, 0) < 0) return fail("does not record at " + std::to_string(rate) + " Hz");
	snd_pcm_uframes_t buffer = rate / 2, period = rate / 40;
	snd_pcm_hw_params_set_buffer_size_near(pcm_, hw, &buffer);
	snd_pcm_hw_params_set_period_size_near(pcm_, hw, &period, nullptr);
	if ((err = snd_pcm_hw_params(pcm_, hw)) < 0) return fail(std::string("cannot be set up: ") + snd_strerror(err));
	period_ = std::max<snd_pcm_uframes_t>(period, 64);
	{
		std::lock_guard lock(mutex_);
		recording_ = {};
		recording_.rate = rate;
		recording_.bits = format_ == SND_PCM_FORMAT_S16_LE ? 16 : format_ == SND_PCM_FORMAT_S32_LE ? 32 : 24;
		recording_.channels = channels;
		recording_.layout = layout;
		most_ = size_t(longest * rate) * channels;
		recording_.samples.reserve(std::min<size_t>(most_, size_t(rate) * channels * 6));
	}
	if ((err = snd_pcm_prepare(pcm_)) < 0 || (err = snd_pcm_start(pcm_)) < 0) return fail(std::string("does not begin to record: ") + snd_strerror(err));
	stop_ = false;
	reader_ = std::thread([this] { read(); });
	return true;
}

void AlsaCapture::read() {
	const unsigned width = unsigned(snd_pcm_format_physical_width(snd_pcm_format_t(format_)) / 8);
	uint32_t channels = 0;
	{
		std::lock_guard lock(mutex_);
		channels = recording_.channels;
	}
	std::vector<uint8_t> buffer(size_t(period_) * channels * width);
	while (!stop_) {
		const int ready = snd_pcm_wait(pcm_, 100);
		if (ready < 0 && ready != -EPIPE && ready != -ESTRPIPE) {
			std::lock_guard lock(mutex_);
			recording_.error = std::string("the capture device failed: ") + snd_strerror(ready);
			return;
		}
		const snd_pcm_sframes_t n = snd_pcm_readi(pcm_, buffer.data(), period_);
		if (n == -EAGAIN || n == 0) continue;
		if (n == -EPIPE || n == -ESTRPIPE || ready == -EPIPE) {
			// It overran: what it took meanwhile is lost to the recording, which says so.
			{
				std::lock_guard lock(mutex_);
				++recording_.gaps;
			}
			snd_pcm_prepare(pcm_);
			snd_pcm_start(pcm_);
			continue;
		}
		if (n < 0) {
			std::lock_guard lock(mutex_);
			recording_.error = std::string("the capture device failed: ") + snd_strerror(int(n));
			return;
		}
		std::lock_guard lock(mutex_);
		const size_t count = size_t(n) * channels;
		const size_t room = most_ > recording_.samples.size() ? most_ - recording_.samples.size() : 0;
		const size_t take = std::min(count, room) / channels * channels;
		for (size_t i = 0; i < take; ++i) recording_.samples.push_back(sample_of(buffer.data() + i * width, format_));
		if (take < count) recording_.cut = true;
	}
}

Recording AlsaCapture::stop() {
	stop_ = true;
	if (reader_.joinable()) reader_.join();
	if (pcm_) {
		// What it holds that was not read yet belongs to the recording too.
		const unsigned width = unsigned(snd_pcm_format_physical_width(snd_pcm_format_t(format_)) / 8);
		std::lock_guard lock(mutex_);
		const uint32_t channels = recording_.channels;
		std::vector<uint8_t> buffer(size_t(period_) * channels * width);
		for (int round = 0; round < 64 && channels > 0; ++round) {
			const snd_pcm_sframes_t n = snd_pcm_readi(pcm_, buffer.data(), period_);
			if (n <= 0) break;
			const size_t count = size_t(n) * channels;
			const size_t room = most_ > recording_.samples.size() ? most_ - recording_.samples.size() : 0;
			const size_t take = std::min(count, room) / channels * channels;
			for (size_t i = 0; i < take; ++i) recording_.samples.push_back(sample_of(buffer.data() + i * width, format_));
			if (take < count) recording_.cut = true;
		}
		snd_pcm_drop(pcm_);
		snd_pcm_close(pcm_);
		pcm_ = nullptr;
	}
	reservation_.reset();
	std::lock_guard lock(mutex_);
	Recording out = std::move(recording_);
	recording_ = {};
	return out;
}

std::vector<DeviceCaps> list_alsa_inputs() {
	alsa_quiet();
	std::vector<DeviceCaps> out;
	for (int card = -1; snd_card_next(&card) == 0 && card >= 0;) {
		snd_ctl_t* ctl = nullptr;
		if (snd_ctl_open(&ctl, ("hw:" + std::to_string(card)).c_str(), 0) < 0) continue;
		snd_ctl_card_info_t* card_info;
		snd_ctl_card_info_alloca(&card_info);
		if (snd_ctl_card_info(ctl, card_info) < 0) {
			snd_ctl_close(ctl);
			continue;
		}
		for (int device = -1; snd_ctl_pcm_next_device(ctl, &device) == 0 && device >= 0;) {
			snd_pcm_info_t* info;
			snd_pcm_info_alloca(&info);
			snd_pcm_info_set_device(info, (unsigned)device);
			snd_pcm_info_set_subdevice(info, 0);
			snd_pcm_info_set_stream(info, SND_PCM_STREAM_CAPTURE);
			if (snd_ctl_pcm_info(ctl, info) < 0) continue;   // no capture on this one
			DeviceCaps caps;
			caps.id = std::string("hw:CARD=") + snd_ctl_card_info_get_id(card_info) + ",DEV=" + std::to_string(device);
			caps.name = std::string(snd_ctl_card_info_get_name(card_info)) + ", " + snd_pcm_info_get_name(info);
			caps.hardware = true;
			out.push_back(std::move(caps));
		}
		snd_ctl_close(ctl);
	}
	// What can carry the samples back as they are first (a digital input, a card's own loopback),
	// in the order the cards come; what is likely analogue (a microphone, a line input) after it.
	const auto digital = [](const DeviceCaps& c) {
		std::string name = c.name;
		for (char& ch : name) ch = char(std::tolower((unsigned char)ch));
		for (const char* word : {"loopback", "digital", "iec958", "s/pdif", "spdif", "aes", "optical", "toslink", "coax", "adat", "hdmi"})
			if (name.find(word) != std::string::npos) return true;
		return false;
	};
	std::stable_partition(out.begin(), out.end(), digital);
	return out;
}

}  // namespace arietta
