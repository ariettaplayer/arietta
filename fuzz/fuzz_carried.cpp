// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// The samples of a PCM file looked at for DTS or bursts carried in them, and turned back into
// the stream where they are found; and (the first byte's second bit) a WAV file read for such
// samples by its own reader (wav_samples: the chunks to its data, read, a jump).
#include <cstring>
#include <vector>

#include "engine/carried.h"
#include "fuzz_common.h"

using namespace arietta;

namespace {

// What wav_samples takes its names from.
class Described final : public Source {
public:
	const AudioFormat& format() const override { return format_; }
	std::string codec() const override { return "WAV"; }
	const TrackInfo& info() const override { return info_; }
	double duration() const override { return 0; }
	size_t read(uint8_t*, size_t) override { return 0; }
	bool seek(double) override { return false; }

private:
	AudioFormat format_;
	TrackInfo info_;
};

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
	if (size < 1) return 0;
	if (data[0] & 2) {
		const std::string path = fuzz::as_file(".wav", data + 1, size - 1);
		const Described described;
		std::unique_ptr<Source> wav = wav_samples(path, described);
		if (wav) {
			std::vector<uint8_t> piece(16384);
			size_t total = 0;
			for (size_t n; total < (1u << 22) && (n = wav->read(piece.data(), piece.size())) > 0;) total += n;
			if (wav->seek(wav->duration() / 2)) wav->read(piece.data(), piece.size());
		}
		return 0;
	}
	const uint32_t rate = (data[0] & 1) ? 48000 : 44100;
	std::vector<int16_t> samples((size - 1) / 2);
	if (!samples.empty()) std::memcpy(samples.data(), data + 1, samples.size() * 2);
	const Carried found = find_carried(samples.data(), samples.size(), rate);
	if (found.coding != Coding::None) {
		Uncarrier uncarrier(found);
		std::vector<uint8_t> out;
		for (size_t at = 0; at < samples.size(); at += 4096) uncarrier.put(samples.data() + at, std::min<size_t>(4096, samples.size() - at), out);
	}
	return 0;
}
