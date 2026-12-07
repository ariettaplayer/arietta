// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/dst_decoder.h"

#include <algorithm>
#include <array>

#include "dstdec.h"

namespace arietta {

uint32_t dsd_frame_crc(const uint8_t* dsd, size_t bytes) {
	static const auto table = [] {
		std::array<uint32_t, 256> t{};
		for (uint32_t i = 0; i < 256; ++i) {
			uint32_t c = i << 24;
			for (int k = 0; k < 8; ++k) c = c & 0x80000000u ? (c << 1) ^ 0x80000011u : c << 1;
			t[i] = c;
		}
		return t;
	}();
	uint32_t crc = 0;
	for (size_t i = 0; i < bytes; ++i) crc = (crc << 8) ^ table[(crc >> 24) ^ dsd[i]];
	return crc;
}

struct DstDecoder::Job {
	std::vector<uint8_t> data;   // the DST frame going in, the DSD frame coming out
	std::optional<uint32_t> crc;  // the file's checksum of the DSD
	bool done = false;
	bool agrees = false;          // decoded, and its DSD agrees with the checksum
};

DstDecoder::DstDecoder(unsigned channels, unsigned bytes_per_channel, unsigned threads)
	: channels_(channels), bytes_per_channel_(bytes_per_channel), frame_bytes_(static_cast<size_t>(channels) * bytes_per_channel) {
	if (threads == 0) threads = std::clamp(std::thread::hardware_concurrency(), 1u, 4u);
	depth_ = 2u * threads;
	workers_.reserve(threads);
	for (unsigned i = 0; i < threads; ++i) workers_.emplace_back([this] { work(); });
}

DstDecoder::~DstDecoder() {
	{
		std::lock_guard lock(mutex_);
		stop_ = true;
	}
	work_cv_.notify_all();
	for (auto& t : workers_) t.join();
}

void DstDecoder::work() {
	const auto decoder = std::make_unique<dstdec::FrameDecoder>();
	const bool usable = decoder->configure(channels_, bytes_per_channel_);
	std::vector<uint8_t> out;

	std::unique_lock lock(mutex_);
	for (;;) {
		work_cv_.wait(lock, [&] { return stop_ || !todo_.empty(); });
		if (stop_) return;
		const std::shared_ptr<Job> job = std::move(todo_.front());
		todo_.pop_front();
		lock.unlock();

		out.assign(frame_bytes_, dstdec::kDsdSilence);
		const dstdec::Result result =
			usable ? decoder->decode(job->data.data(), job->data.size(), out.data()) : dstdec::Result::Invalid;
		const bool agrees = result == dstdec::Result::Ok && job->crc && dsd_frame_crc(out.data(), out.size()) == *job->crc;

		lock.lock();
		job->data.swap(out);
		job->agrees = agrees;
		if (result != dstdec::Result::Ok) job->crc.reset();   // silence already, and counted
		job->done = true;
		if (result != dstdec::Result::Ok) ++damaged_;
		if (result == dstdec::Result::Unsupported) ++unsupported_;
		done_cv_.notify_all();
	}
}

size_t DstDecoder::pending() const {
	std::lock_guard lock(mutex_);
	return order_.size();
}

void DstDecoder::push(std::vector<uint8_t> dst_frame, std::optional<uint32_t> crc) {
	auto job = std::make_shared<Job>();
	job->data = std::move(dst_frame);
	job->crc = crc;
	{
		std::lock_guard lock(mutex_);
		order_.push_back(job);
		todo_.push_back(std::move(job));
	}
	work_cv_.notify_one();
}

void DstDecoder::push_decoded(std::vector<uint8_t> dsd) {
	auto job = std::make_shared<Job>();
	job->data = std::move(dsd);
	job->done = true;
	std::lock_guard lock(mutex_);
	order_.push_back(std::move(job));
}

void DstDecoder::push_silence() { push_decoded(std::vector<uint8_t>(frame_bytes_, dstdec::kDsdSilence)); }

bool DstDecoder::pop(std::vector<uint8_t>& dsd) {
	std::unique_lock lock(mutex_);
	if (order_.empty()) return false;
	const std::shared_ptr<Job> job = order_.front();
	done_cv_.wait(lock, [&] { return job->done; });
	order_.pop_front();
	// The checksum is weighed here, in the order of the frames, so that what is believed does not
	// depend on which worker was quicker.
	if (job->crc) {
		if (job->agrees) {
			++agreed_;
			believed_ = true;
		} else if (believed_) {
			job->data.assign(frame_bytes_, dstdec::kDsdSilence);
			++failed_;
			++damaged_;
		}
	}
	dsd.swap(job->data);
	return true;
}

void DstDecoder::clear() {
	std::lock_guard lock(mutex_);
	// A frame a worker is decoding right now finishes into its own Job, which nobody looks at again.
	todo_.clear();
	order_.clear();
}

uint64_t DstDecoder::damaged_frames() const {
	std::lock_guard lock(mutex_);
	return damaged_;
}

uint64_t DstDecoder::unsupported_frames() const {
	std::lock_guard lock(mutex_);
	return unsupported_;
}

uint64_t DstDecoder::checksums_agreed() const {
	std::lock_guard lock(mutex_);
	return agreed_;
}

uint64_t DstDecoder::checksums_failed() const {
	std::lock_guard lock(mutex_);
	return failed_;
}

}  // namespace arietta
