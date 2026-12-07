// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Decodes DST frames on worker threads and returns the DSD frames in the order they were queued.
// DST frames are independent of each other, so they can be decoded in parallel.
//
// push*(), pop() and clear() must all be called from the same thread.
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

namespace arietta {

// The checksum DSDIFF keeps beside a DST frame (its 'DSTC' chunk, DSDIFF 1.5, 3.4.3): over the
// frame's DSD as decoded (channels interleaved by the byte), most significant bit first,
// polynomial x^32 + x^31 + x^4 + 1, from zero, nothing reflected or added.
uint32_t dsd_frame_crc(const uint8_t* dsd, size_t bytes);

class DstDecoder {
public:
	// bytes_per_channel: DSD bytes per channel in one frame (4704 for DSD64 at 75 frames/s).
	// threads == 0 picks a default (up to 4).
	DstDecoder(unsigned channels, unsigned bytes_per_channel, unsigned threads = 0);
	~DstDecoder();
	DstDecoder(const DstDecoder&) = delete;
	DstDecoder& operator=(const DstDecoder&) = delete;

	// Number of frames worth keeping queued so that every worker thread has something to do.
	size_t depth() const { return depth_; }
	// Frames queued and not yet taken with pop().
	size_t pending() const;

	// A compressed frame, with the checksum of its DSD where the file has one. A frame whose DSD
	// does not agree with it comes out as silence and counts as damaged, but only once a frame of
	// the same stream has agreed: until then the checksums may be of another kind, and a whole
	// file would be silent.
	void push(std::vector<uint8_t> dst_frame, std::optional<uint32_t> crc = std::nullopt);
	void push_decoded(std::vector<uint8_t> dsd);     // a frame that needs no decoding; keeps its place in the order
	void push_silence();                             // one frame of DSD silence; keeps its place in the order
	// Takes the oldest queued frame, waiting until it is decoded. Returns false if nothing is queued.
	bool pop(std::vector<uint8_t>& dsd);
	// Forgets everything queued (after a seek).
	void clear();

	// Frames that could not be decoded and were delivered as silence.
	uint64_t damaged_frames() const;
	// The part of damaged_frames() that was well-formed DST using a feature the decoder lacks.
	uint64_t unsupported_frames() const;
	// Frames whose checksum agreed, and the part of damaged_frames() whose checksum did not.
	uint64_t checksums_agreed() const;
	uint64_t checksums_failed() const;

private:
	struct Job;
	void work();

	const unsigned channels_;
	const unsigned bytes_per_channel_;
	const size_t frame_bytes_;
	size_t depth_ = 1;

	mutable std::mutex mutex_;
	std::condition_variable work_cv_, done_cv_;
	std::deque<std::shared_ptr<Job>> todo_;     // not yet picked up by a worker
	std::deque<std::shared_ptr<Job>> order_;    // everything queued, oldest first
	std::vector<std::thread> workers_;
	bool stop_ = false;
	uint64_t damaged_ = 0, unsupported_ = 0;
	uint64_t agreed_ = 0, failed_ = 0;
	bool believed_ = false;                     // a checksum of this stream has agreed
};

}  // namespace arietta
