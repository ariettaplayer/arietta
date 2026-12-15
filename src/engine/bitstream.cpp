// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/bitstream.h"

#include <algorithm>
#include <cstring>
#include <iterator>

namespace arietta {

namespace {

// The bit rates of Dolby Digital in kbit/s, by the upper five bits of the frame size code (A/52, table 5.18).
constexpr unsigned kAc3BitRates[19] = {32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 384, 448, 512, 576, 640};

// IEC 61937: the two words every burst begins with, and the kinds of data.
constexpr unsigned kSyncA = 0xF872, kSyncB = 0x4E1F;
constexpr unsigned kTypeAc3 = 0x01, kTypeEac3 = 0x15, kTypeDts512 = 0x0B, kTypeDts1024 = 0x0C, kTypeDts2048 = 0x0D, kTypeDtsHd = 0x11, kTypeTrueHd = 0x16;
// A burst of Dolby Digital lasts the 1536 samples of its frame; one of Dolby Digital Plus six
// blocks of 256 samples at four times the rate. Both in frames of two 16-bit words.
constexpr size_t kAc3Burst = 1536 * 4, kEac3Burst = 6144 * 4;

// Dolby TrueHD: the frame ("MAT", for Metadata-enhanced Audio Transmission) and its burst, and
// the three codes that stand at fixed places in every frame. A frame lasts 24 units of the
// stream (20 ms at the 48 kHz rates), which at the carrier's 768,000 words a second (eight
// channels at 192 kHz, or 705,600 at 176.4) is 61440 bytes: the time of one unit is 2560 bytes.
constexpr size_t kMatBurst = 61440, kMatFrame = 61424, kMatUnitRoom = 2560;
constexpr uint8_t kMatStart[20] = {0x07, 0x9E, 0x00, 0x03, 0x84, 0x01, 0x01, 0x01, 0x80, 0x00, 0x56, 0xA5, 0x3B, 0xF4, 0x81, 0x83, 0x49, 0x80, 0x77, 0xE0};
constexpr uint8_t kMatMiddle[12] = {0xC3, 0xC1, 0x42, 0x49, 0x3B, 0xFA, 0x82, 0x83, 0x49, 0x80, 0x77, 0xE0};
constexpr uint8_t kMatEnd[16] = {0xC3, 0xC2, 0xC0, 0xC4, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x97, 0x11};
struct MatCode {
	size_t at;
	const uint8_t* code;
	size_t size;
};
constexpr MatCode kMatCodes[3] = {{0, kMatStart, sizeof kMatStart}, {30708, kMatMiddle, sizeof kMatMiddle}, {kMatFrame - sizeof kMatEnd, kMatEnd, sizeof kMatEnd}};

// DTS-HD: the head in front of a frame in its burst (then the frame's length, two bytes).
constexpr uint8_t kDtsHdHead[10] = {0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xFE, 0xFE};

uint32_t be32(const uint8_t* d) { return (uint32_t)d[0] << 24 | (uint32_t)d[1] << 16 | (uint32_t)d[2] << 8 | d[3]; }

}  // namespace

DolbyFrame dolby_frame(const uint8_t* d, size_t size) {
	DolbyFrame f;
	if (size < 6 || d[0] != 0x0B || d[1] != 0x77) return f;
	const unsigned bsid = d[5] >> 3;
	if (bsid <= 10) {
		// Dolby Digital: the rate and a code for the frame's size; always six blocks.
		const unsigned fscod = d[4] >> 6, size_code = d[4] & 0x3F;
		if (fscod == 3 || size_code >= 38) return f;
		const unsigned rate = kAc3BitRates[size_code >> 1];
		const size_t words = fscod == 0 ? rate * 2 : fscod == 1 ? rate * 320 / 147 + (size_code & 1) : rate * 3;
		f.rate = fscod == 0 ? 48000 : fscod == 1 ? 44100 : 32000;
		f.bytes = words * 2;
		f.mode = d[5] & 7;
	} else if (bsid <= 16) {
		// Dolby Digital Plus: the kind of stream and its number, the size, the rate, the blocks.
		const unsigned kind = d[2] >> 6;
		if (kind == 3) return f;
		f.plus = true;
		f.independent = kind != 1;
		f.substream = (d[2] >> 3) & 7;
		f.bytes = ((((size_t)d[2] & 7) << 8 | d[3]) + 1) * 2;
		const unsigned fscod = d[4] >> 6, second = (d[4] >> 4) & 3;
		if (fscod == 3) {
			if (second == 3) return f;
			f.rate = second == 0 ? 24000 : second == 1 ? 22050 : 16000;      // the half rates: six blocks always
		} else {
			f.rate = fscod == 0 ? 48000 : fscod == 1 ? 44100 : 32000;
			static const unsigned blocks[4] = {1, 2, 3, 6};
			f.blocks = blocks[second];
		}
	} else {
		return f;
	}
	f.valid = f.bytes >= 8;
	return f;
}

DtsFrame dts_frame(const uint8_t* d, size_t size) {
	DtsFrame f;
	if (size < 10) return f;
	uint8_t head[10];
	if (be32(d) == 0x7FFE8001) {
		std::memcpy(head, d, sizeof head);
	} else if (be32(d) == 0xFE7F0180) {
		for (size_t i = 0; i < sizeof head; i += 2) {
			head[i] = d[i + 1];
			head[i + 1] = d[i];
		}
		f.swapped = true;
	} else {
		return f;
	}
	// After the sync word: the kind of frame (1 bit), a count of samples short of a block (5),
	// whether a check sum is there (1), the blocks of 32 samples less one (7), the frame's size
	// in bytes less one (14), the arrangement of channels (6), the rate (4).
	const unsigned blocks = ((unsigned)(head[4] << 8 | head[5]) >> 2 & 0x7F) + 1;
	const size_t bytes = (((size_t)head[5] << 16 | (size_t)head[6] << 8 | head[7]) >> 4 & 0x3FFF) + 1;
	static const uint32_t rates[16] = {0, 8000, 16000, 32000, 0, 0, 11025, 22050, 44100, 0, 0, 12000, 24000, 48000, 0, 0};
	f.rate = rates[head[8] >> 2 & 0x0F];
	f.samples = blocks * 32;
	f.bytes = bytes;
	f.valid = f.rate != 0 && blocks >= 6 && bytes >= 96;
	return f;
}

size_t dts_substream_bytes(const uint8_t* d, size_t size) {
	if (size < 12 || be32(d) != 0x64582025) return 0;
	// After the sync word: 8 bits for the maker's use, the substream's number (2), whether its
	// sizes are long (1), then the size of its head and of the whole, each less one: 8 and 16
	// bits, or 12 and 20.
	uint64_t bits = 0;
	for (size_t i = 4; i < 12; ++i) bits = bits << 8 | d[i];
	const bool wide = (bits >> 53 & 1) != 0;
	return wide ? (size_t)(bits >> 21 & 0xFFFFF) + 1 : (size_t)(bits >> 29 & 0xFFFF) + 1;
}

uint32_t dts_core_rate(uint32_t rate) {
	if (rate == 32000) return 32000;
	if (rate == 44100 || rate == 88200 || rate == 176400) return 44100;
	if (rate == 48000 || rate == 96000 || rate == 192000) return 48000;
	return 0;
}

TrueHdUnit truehd_unit(const uint8_t* d, size_t size) {
	TrueHdUnit u;
	if (size < 4) return u;
	// Four bits of check, the unit's length in 16-bit words (12 bits), its time (16).
	const size_t bytes = (size_t)((d[0] & 0x0F) << 8 | d[1]) * 2;
	if (bytes < 4 || bytes > size) {
		u.bytes = bytes;               // how much it says it is, for one cut into pieces
		return u;
	}
	u.bytes = bytes;
	u.timing = (uint16_t)(d[2] << 8 | d[3]);
	// A unit that describes the stream: its sync word, then the code of its rate.
	if (bytes >= 10 && d[4] == 0xF8 && d[5] == 0x72 && d[6] == 0x6F && (d[7] == 0xBA || d[7] == 0xBB)) {
		const unsigned code = (d[7] == 0xBA ? d[8] : d[9]) >> 4;
		static const uint32_t rates[16] = {48000, 96000, 192000, 0, 0, 0, 0, 0, 44100, 88200, 176400, 0, 0, 0, 0, 0};
		if (rates[code] == 0) return u;
		u.major_sync = true;
		u.rate = rates[code];
		u.samples = 40u << (code & 3);
	}
	u.valid = true;
	return u;
}

AudioFormat coded_format(Coding coding, uint32_t coded_rate, uint32_t coded_channels, bool objects) {
	AudioFormat f;
	f.kind = SampleKind::Coded;
	f.pcm = PcmFormat::S16;
	f.bits = 16;
	f.coding = coding;
	f.coded_rate = coded_rate;
	f.coded_channels = coded_channels;
	f.objects = objects;
	// The carrier: a digital output runs at 32, 44.1 and 48 kHz and their doubles and fourfolds.
	const bool usual = coded_rate == 44100 || coded_rate == 48000;
	if (coding == Coding::Ac3 && (usual || coded_rate == 32000)) {
		f.rate = coded_rate;
		f.channels = 2;
	} else if (coding == Coding::Eac3 && usual) {
		f.rate = coded_rate * 4;
		f.channels = 2;
	} else if (coding == Coding::Dts && dts_core_rate(coded_rate) != 0) {
		f.rate = dts_core_rate(coded_rate);
		f.channels = 2;
	} else if (coding == Coding::DtsHd && (dts_core_rate(coded_rate) == 44100 || dts_core_rate(coded_rate) == 48000)) {
		// HDMI's "high bit rate": eight channels at four times the core's rate.
		f.rate = dts_core_rate(coded_rate) * 4;
		f.channels = 8;
	} else if (coding == Coding::TrueHd && coded_rate <= 192000 && (coded_rate % 48000 == 0 || coded_rate % 44100 == 0) && coded_rate != 0) {
		f.rate = coded_rate % 48000 == 0 ? 192000 : 176400;
		f.channels = 8;
	}
	return f;
}

BurstPacker::BurstPacker(Coding coding) : coding_(coding) {
	if (coding == Coding::TrueHd) mat_.resize(kMatFrame);
}

size_t pause_period(Coding coding) {
	switch (coding) {
		case Coding::Ac3:
		case Coding::Dts:
		case Coding::DtsHd: return 3;
		case Coding::Eac3:
		case Coding::TrueHd: return 4;
		case Coding::None: break;
	}
	return 1;
}

void pause_bursts(Coding coding, unsigned channels, size_t frames, unsigned gap, uint8_t* out) {
	const size_t period = pause_period(coding) * channels, words = frames * channels;
	std::memset(out, 0, words * 2);
	if (period < 6) return;   // no room for a burst: nothing but silence
	const auto word = [out](size_t i, unsigned w) {
		out[2 * i] = (uint8_t)w;
		out[2 * i + 1] = (uint8_t)(w >> 8);
	};
	for (size_t at = 0; at + period <= words; at += period) {
		word(at, kSyncA);
		word(at + 1, kSyncB);
		word(at + 2, 3);       // a pause; no error, nothing type-dependent, stream 0
		word(at + 3, 32);      // its payload, in bits
		if (at == 0) word(at + 4, std::min(gap, 0xFFFFu));
	}
}

bool burst_begins(const uint8_t* frame, size_t sample_bytes) {
	const uint8_t* a = frame + sample_bytes - 2;
	const uint8_t* b = frame + 2 * sample_bytes - 2;
	return (a[0] | a[1] << 8) == kSyncA && (b[0] | b[1] << 8) == kSyncB;
}

size_t BurstPacker::burst_bytes(Coding coding) {
	return coding == Coding::Ac3 ? kAc3Burst : coding == Coding::Eac3 ? kEac3Burst : coding == Coding::TrueHd ? kMatBurst : 0;
}

void BurstPacker::words(std::vector<uint8_t>& out, const uint8_t* data, size_t size) {
	// Two bytes to a word, the first in the word's upper half; a last byte alone at the top.
	const size_t at = out.size();
	out.resize(at + (size + 1) / 2 * 2);
	uint8_t* p = out.data() + at;
	for (size_t i = 0; i + 1 < size; i += 2) {
		*p++ = data[i + 1];
		*p++ = data[i];
	}
	if (size & 1) {
		*p++ = 0;
		*p++ = data[size - 1];
	}
}

void BurstPacker::burst(std::vector<uint8_t>& out, unsigned type, unsigned info, size_t length_field, const uint8_t* data, size_t size, size_t whole) {
	if (whole == 0 || size + 8 > whole || length_field > 0xFFFF) {
		++passed_over_;                // more than a burst holds: it cannot be carried
		return;
	}
	const size_t at = out.size();
	out.resize(at + whole, 0);
	uint8_t* p = out.data() + at;
	const auto word = [&p](unsigned w) {
		*p++ = (uint8_t)w;
		*p++ = (uint8_t)(w >> 8);
	};
	word(kSyncA);
	word(kSyncB);
	word((type & 0x7F) | (info & 0x1F) << 8);
	word((unsigned)length_field);
	// The frame's bytes, two to a word, the first of each pair in the word's upper half.
	for (size_t i = 0; i + 1 < size; i += 2) {
		*p++ = data[i + 1];
		*p++ = data[i];
	}
	if (size & 1) {
		*p++ = 0;
		*p++ = data[size - 1];
	}
}

void BurstPacker::close_unit(std::vector<uint8_t>& out) {
	if (!unit_.empty()) burst(out, kTypeEac3, 0, unit_.size(), unit_.data(), unit_.size(), kEac3Burst);      // its length is said in bytes
	unit_.clear();
	unit_blocks_ = 0;
}

void BurstPacker::put(const uint8_t* data, size_t size, std::vector<uint8_t>& out) {
	if (coding_ == Coding::Dts || coding_ == Coding::DtsHd) return put_dts(data, size, out);
	if (coding_ == Coding::TrueHd) return put_truehd(data, size, out);
	bool lost = false;
	for (size_t at = 0; at < size;) {
		const DolbyFrame f = dolby_frame(data + at, size - at);
		if (!f.valid || f.bytes > size - at) {
			// No frame here (damage, or something else in the file): on to the next that is one.
			if (!lost) ++passed_over_;
			lost = true;
			++at;
			continue;
		}
		lost = false;
		if (coding_ == Coding::Ac3) {
			if (!f.plus) {
				burst(out, kTypeAc3, f.mode, f.bytes * 8, data + at, f.bytes, kAc3Burst);      // its length is said in bits
				audio_rate_ = f.rate;
			} else {
				++passed_over_;
			}
		} else if (coding_ == Coding::Eac3) {
			// A unit is six blocks of the first stream with everything that belongs to them: it is
			// complete when that stream's next frame comes after the sixth block.
			if (f.independent && f.substream == 0) {
				if (unit_blocks_ >= 6) close_unit(out);
				unit_blocks_ += f.blocks;
				audio_rate_ = f.rate;
				unit_.insert(unit_.end(), data + at, data + at + f.bytes);
			} else if (!unit_.empty() && unit_.size() + f.bytes > kEac3Burst - 8) {
				// More than a burst holds (a stream whose first stream's next frame never comes): the
				// unit is given up, so that a damaged file is not gathered whole.
				++passed_over_;
				unit_.clear();
				unit_blocks_ = 0;
			} else if (!unit_.empty()) {
				unit_.insert(unit_.end(), data + at, data + at + f.bytes);
			} else {
				++passed_over_;        // more channels for a frame that never came
			}
		}
		at += f.bytes;
	}
}

// --- DTS ---------------------------------------------------------------------------------------

void BurstPacker::put_dts(const uint8_t* data, size_t size, std::vector<uint8_t>& out) {
	// What was left of the last piece comes first, so that what is looked at begins where a
	// frame does. A stream in words of the other byte order (which its first sync word says) is
	// turned round from there: all that follows reads words high byte first.
	std::vector<uint8_t> raw, work;
	if (!carry_.empty()) {
		raw = std::move(carry_);
		carry_.clear();
		raw.insert(raw.end(), data, data + size);
		data = raw.data();
		size = raw.size();
	}
	const uint8_t* const as_it_came = data;
	if (size >= 4 && be32(data) == 0xFE7F0180) dts_turned_ = true;
	else if (size >= 4 && be32(data) == 0x7FFE8001) dts_turned_ = false;
	if (dts_turned_) {
		work.assign(data, data + size);
		for (size_t i = 0; i + 1 < work.size(); i += 2) std::swap(work[i], work[i + 1]);
		data = work.data();
	}
	bool lost = false;
	for (size_t at = 0; at < size;) {
		const DtsFrame f = dts_frame(data + at, size - at);
		if (f.valid && f.bytes <= size - at) {
			// A core begins a frame: the one before is complete.
			close_dts(out);
			unit_.assign(data + at, data + at + f.bytes);
			core_bytes_ = f.bytes;
			dts_samples_ = f.samples;
			audio_rate_ = f.rate;
			at += f.bytes;
			lost = false;
			continue;
		}
		const size_t extra = dts_substream_bytes(data + at, size - at);
		if (extra > 0 && extra <= size - at) {
			// What DTS-HD adds to the core before it.
			// (Not beyond a mebibyte: a core followed by nothing but substreams would be gathered to the
			// end of the file. close_dts() sends the core alone where the frame is too big for its time.)
			if (!unit_.empty() && unit_.size() + extra <= (1u << 20)) unit_.insert(unit_.end(), data + at, data + at + extra);
			else ++passed_over_;           // one with no core before it (some streams begin so)
			at += extra;
			lost = false;
			continue;
		}
		if ((f.valid && f.bytes > size - at) || extra > size - at || size - at < 12) {
			carry_.assign(as_it_came + at, as_it_came + size);      // its end comes with the next piece
			return;
		}
		if (!lost) ++passed_over_;
		lost = true;
		++at;
	}
}

void BurstPacker::close_dts(std::vector<uint8_t>& out) {
	if (unit_.empty()) return;
	if (coding_ == Coding::Dts) {
		// The core alone, in a burst as long as its samples last at the core's rate, two channels.
		const size_t whole = (size_t)dts_samples_ * 4;
		const unsigned type = dts_samples_ == 512 ? kTypeDts512 : dts_samples_ == 1024 ? kTypeDts1024 : dts_samples_ == 2048 ? kTypeDts2048 : 0;
		if (type == 0) ++passed_over_;
		else if (core_bytes_ == whole) words(out, unit_.data(), core_bytes_);      // it fills its time: no room for a head, and none is needed
		else burst(out, type, 0, (core_bytes_ + 1) / 2 * 2 * 8, unit_.data(), core_bytes_, whole);   // its length in bits
	} else {
		// Core and substream behind the head of DTS-HD, in a burst as long as the frame lasts in
		// the eight channels at four times the rate (in frames of two words: sixteen times the
		// core's samples). Its kind says that length.
		const size_t period = (size_t)dts_samples_ * 16;
		unsigned subtype = 0;
		while (subtype < 6 && (size_t)512 << subtype != period) ++subtype;
		const size_t whole = period * 4;
		if (subtype == 6) {
			++passed_over_;
		} else {
			// More than its time can carry: the core alone, for this frame.
			const size_t frame = 12 + unit_.size() + 8 > whole ? core_bytes_ : unit_.size();
			std::vector<uint8_t> payload(kDtsHdHead, kDtsHdHead + sizeof kDtsHdHead);
			payload.push_back((uint8_t)(frame >> 8));
			payload.push_back((uint8_t)frame);
			payload.insert(payload.end(), unit_.begin(), unit_.begin() + (std::ptrdiff_t)frame);
			// Its length in bytes, brought to 8 more than a multiple of 16 (as receivers are said to want).
			const size_t length = (payload.size() + 8 + 15) / 16 * 16 - 8;
			burst(out, kTypeDtsHd, subtype, length, payload.data(), payload.size(), whole);
		}
	}
	unit_.clear();
	core_bytes_ = 0;
}

// --- Dolby TrueHD ------------------------------------------------------------------------------

void BurstPacker::put_truehd(const uint8_t* data, size_t size, std::vector<uint8_t>& out) {
	std::vector<uint8_t> work;
	if (!carry_.empty()) {
		work = std::move(carry_);
		carry_.clear();
		work.insert(work.end(), data, data + size);
		data = work.data();
		size = work.size();
	}
	// Only a unit that describes the stream has a sync word; out of step, the stream is taken up
	// again at the next such unit (twice a second at least).
	const auto describes = [&](size_t at) {
		return size - at >= 8 && data[at + 4] == 0xF8 && data[at + 5] == 0x72 && data[at + 6] == 0x6F && (data[at + 7] == 0xBA || data[at + 7] == 0xBB);
	};
	for (size_t at = 0; at < size;) {
		if (truehd_lost_) {
			while (at < size && !describes(at)) {
				if (size - at < 8) {
					carry_.assign(data + at, data + size);
					return;
				}
				++at;
			}
			if (at == size) return;
			truehd_lost_ = false;
		}
		const TrueHdUnit u = truehd_unit(data + at, size - at);
		if (!u.valid) {
			// A unit whose end (or head) is in the next piece waits for it; anything else is no unit.
			if (size - at < 4 || (u.bytes >= 4 && u.bytes > size - at)) {
				carry_.assign(data + at, data + size);
				return;
			}
			++passed_over_;
			truehd_lost_ = true;
			last_room_ = 0;            // the time from the unit before says nothing across a gap
			++at;
			continue;
		}
		if (u.major_sync) {
			unit_samples_ = u.samples;
			audio_rate_ = u.rate;
		}
		// Before the first description of the stream its units cannot be placed (and could not be decoded).
		if (unit_samples_ != 0) mat_unit(data + at, u.bytes, u.timing, out);
		at += u.bytes;
	}
}

// After FFmpeg's muxer of such streams (libavformat/spdifenc.c, LGPL-2.1-or-later), which is
// what receivers are known to take: each unit stands where its time says, counted from where
// the unit before stood. The room between is zeros, and a code that falls into it counts as
// part of it; a unit may run across a code (and into the next frame). A time that makes no
// sense leaves no room.
void BurstPacker::mat_unit(const uint8_t* data, size_t size, uint16_t timing, std::vector<uint8_t>& out) {
	size_t room = 0;
	if (last_room_ > 0) {
		const uint16_t since = (uint16_t)(timing - last_timing_);
		const long want = (long)since * (long)kMatUnitRoom / (long)unit_samples_ - (long)last_room_;
		if (want >= 0 && want < (long)kMatFrame / 2) room = (size_t)want;
	}
	size_t taken = size;              // of the frame, by this unit and the codes within it
	size_t next = 0;
	while (next < std::size(kMatCodes) && mat_filled_ > kMatCodes[next].at) ++next;
	while (room > 0 || size > 0 || kMatCodes[next].at == mat_filled_) {
		if (kMatCodes[next].at == mat_filled_) {
			const MatCode& code = kMatCodes[next];
			std::memcpy(mat_.data() + mat_filled_, code.code, code.size);
			mat_filled_ += code.size;
			size_t counted = code.size;
			if (++next == std::size(kMatCodes)) {
				// The frame is full: out it goes, and the next begins (with the start of its burst's time).
				burst(out, kTypeTrueHd, 0, kMatFrame, mat_.data(), kMatFrame, kMatBurst);
				mat_filled_ = 0;
				next = 0;
				counted += kMatBurst - kMatFrame;
			}
			const size_t as_room = std::min(room, counted);
			room -= as_room;
			taken += counted - as_room;
		}
		if (room > 0) {
			const size_t n = std::min(room, kMatCodes[next].at - mat_filled_);
			std::memset(mat_.data() + mat_filled_, 0, n);
			mat_filled_ += n;
			room -= n;
			if (room > 0) continue;
		}
		if (size > 0) {
			const size_t n = std::min(size, kMatCodes[next].at - mat_filled_);
			std::memcpy(mat_.data() + mat_filled_, data, n);
			mat_filled_ += n;
			data += n;
			size -= n;
		}
	}
	last_room_ = taken;
	last_timing_ = timing;
}

// The stream ends in a frame that is not full: the rest of it is zeros, and it goes out all the
// same, so that the last units of a track are heard. (FFmpeg's muxer leaves them out.)
void BurstPacker::close_mat(std::vector<uint8_t>& out) {
	if (mat_filled_ <= sizeof kMatStart) return;          // nothing in it but its first code
	size_t next = 0;
	while (next < std::size(kMatCodes) && mat_filled_ > kMatCodes[next].at) ++next;
	for (; next < std::size(kMatCodes); ++next) {
		std::memset(mat_.data() + mat_filled_, 0, kMatCodes[next].at - mat_filled_);
		std::memcpy(mat_.data() + kMatCodes[next].at, kMatCodes[next].code, kMatCodes[next].size);
		mat_filled_ = kMatCodes[next].at + kMatCodes[next].size;
	}
	burst(out, kTypeTrueHd, 0, kMatFrame, mat_.data(), kMatFrame, kMatBurst);
	mat_filled_ = 0;
}

void BurstPacker::finish(std::vector<uint8_t>& out) {
	if (coding_ == Coding::Eac3 && unit_blocks_ >= 6) close_unit(out);
	if (coding_ == Coding::Dts || coding_ == Coding::DtsHd) close_dts(out);
	if (coding_ == Coding::TrueHd) close_mat(out);
	reset();
}

void BurstPacker::reset() {
	unit_.clear();
	unit_blocks_ = 0;
	core_bytes_ = 0;
	carry_.clear();
	dts_turned_ = false;
	mat_filled_ = 0;
	last_room_ = 0;
	truehd_lost_ = false;
}

std::string monitor_in_eld(const uint8_t* eld, size_t size) {
	if (size < 4 + 16) return {};
	const size_t length = std::min<size_t>(eld[4] & 0x1F, size - 20);
	std::string name(reinterpret_cast<const char*>(eld) + 20, length);
	// Names are filled up with spaces or ended early with a zero; what is no plain letter is not kept.
	name = name.substr(0, name.find('\0'));
	for (char& c : name)
		if ((unsigned char)c < 0x20 || (unsigned char)c > 0x7E) c = ' ';
	while (!name.empty() && name.back() == ' ') name.pop_back();
	while (!name.empty() && name.front() == ' ') name.erase(name.begin());
	return name;
}

std::vector<StreamTaken> streams_in_eld(const uint8_t* eld, size_t size) {
	std::vector<StreamTaken> out;
	// Four bytes of head, then the part every such description has: at its fifth byte the length
	// of the monitor's name, at its sixth how many descriptions of audio follow the name.
	if (size < 4 + 16) return out;
	const size_t name_length = eld[4] & 0x1F;
	const size_t count = eld[5] >> 4;
	const size_t first = 4 + 16 + name_length;
	static const uint32_t rates[7] = {32000, 44100, 48000, 88200, 96000, 176400, 192000};
	for (size_t i = 0; i < count; ++i) {
		const size_t at = first + i * 3;
		if (at + 3 > size) break;
		const unsigned code = (eld[at] >> 3) & 0x0F;
		const Coding coding = code == 2 ? Coding::Ac3 : code == 7 ? Coding::Dts : code == 10 ? Coding::Eac3 : code == 11 ? Coding::DtsHd : code == 12 ? Coding::TrueHd : Coding::None;
		if (coding == Coding::None) continue;
		StreamTaken taken;
		taken.coding = coding;
		taken.channels = (eld[at] & 7) + 1;
		for (unsigned bit = 0; bit < 7; ++bit)
			if (eld[at + 1] & (1u << bit)) taken.rates.push_back(rates[bit]);
		// One coding may be described more than once (with other channel counts): the most of each.
		const auto have = std::find_if(out.begin(), out.end(), [&](const StreamTaken& s) { return s.coding == coding; });
		if (have == out.end()) {
			out.push_back(taken);
		} else {
			have->channels = std::max(have->channels, taken.channels);
			for (const uint32_t r : taken.rates)
				if (std::find(have->rates.begin(), have->rates.end(), r) == have->rates.end()) have->rates.push_back(r);
		}
	}
	return out;
}

}  // namespace arietta
