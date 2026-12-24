// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// Measuring the loudness of a whole track (see loudness.h).
#include <algorithm>
#include <cstring>
#include <exception>
#include <memory>

#include "engine/loudness.h"
#include "engine/processor.h"

namespace arietta {

namespace {

// PCM in any of our formats as floats, 1.0 = full scale. Returns the number of frames.
size_t to_floats(const AudioFormat& f, const uint8_t* in, size_t bytes, std::vector<float>& out) {
	const size_t frame = f.frame_bytes();
	if (frame == 0) return 0;
	const size_t frames = bytes / frame, count = frames * f.channels;
	out.resize(count);
	switch (f.pcm) {
	case PcmFormat::S16:
		for (size_t i = 0; i < count; ++i) {
			int16_t v;
			std::memcpy(&v, in + i * 2, 2);
			out[i] = (float)(v / 32768.0);
		}
		break;
	case PcmFormat::S32:
		for (size_t i = 0; i < count; ++i) {
			int32_t v;
			std::memcpy(&v, in + i * 4, 4);
			out[i] = (float)(v / 2147483648.0);
		}
		break;
	case PcmFormat::F32:
		std::memcpy(out.data(), in, count * 4);
		break;
	case PcmFormat::F64:
		for (size_t i = 0; i < count; ++i) {
			double v;
			std::memcpy(&v, in + i * 8, 8);
			out[i] = (float)v;
		}
		break;
	}
	return frames;
}

}  // namespace

LoudnessResult measure_loudness(const TrackRef& ref, const std::function<bool()>& cancelled) {
	LoudnessResult result;
	try {
		const std::unique_ptr<Source> source = open_source(ref);
		// Each part of another kind of audio (a recording that changes its rate: Source::go_on)
		// is measured by itself, and the parts are taken together as an album's tracks are.
		std::vector<std::vector<float>> parts;
		uint64_t round = 0;
		for (;;) {
			const AudioFormat in = source->format();
			AudioFormat pcm = in;
			std::unique_ptr<Processor> to_pcm;
			if (in.kind == SampleKind::DSD) {
				// The lowest rate the converter makes holds everything that counts for loudness, and
				// is the quickest to make: 44.1 kHz for every DSD rate.
				const unsigned multiple = dsd_multiple(in.rate);
				if (multiple != 0) to_pcm = make_dsd_to_pcm(in, in.rate / multiple);
				if (!to_pcm) to_pcm = make_dsd_to_pcm(in);
				if (!to_pcm) {
					result.problem = "this DSD format cannot be converted to PCM";
					return result;
				}
				pcm = to_pcm->output_format();
			}
			if (pcm.channels == 0 || pcm.channels > kMaxChannels || pcm.rate == 0) {
				result.problem = "the audio has no channels or no rate";
				return result;
			}
			const ChannelLayout layout = pcm.speakers();
			LoudnessMeter meter(pcm.rate, std::vector<Channel>(layout.begin(), layout.begin() + pcm.channels));
			std::vector<uint8_t> raw(256 * 1024), converted;
			std::vector<float> samples;
			const size_t frame = in.frame_bytes() == 0 ? 1 : in.frame_bytes();
			const size_t chunk = raw.size() - raw.size() % frame;
			uint64_t frames = 0;
			const auto take = [&](const uint8_t* data, size_t bytes) {
				const size_t n = to_floats(pcm, data, bytes, samples);
				meter.add(samples.data(), n);
				frames += n;
			};
			for (;; ++round) {
				if (cancelled && round % 16 == 0 && cancelled()) {
					result.problem = "stopped";
					return result;
				}
				const size_t n = source->read(raw.data(), chunk);
				if (std::string why = source->not_read(); !why.empty()) {   // (the loudness of silence in its place)
					result.problem = std::move(why);
					return result;
				}
				if (n == 0) break;
				if (to_pcm) {
					converted.clear();
					to_pcm->process(raw.data(), n, converted);
					take(converted.data(), converted.size());
				} else {
					take(raw.data(), n);
				}
			}
			if (to_pcm) {
				converted.clear();
				to_pcm->finish(converted);
				take(converted.data(), converted.size());
			}
			result.sample_peak = std::max(result.sample_peak, meter.sample_peak());
			result.true_peak = std::max(result.true_peak, meter.true_peak());
			result.seconds += (double)frames / pcm.rate;
			parts.push_back(meter.blocks());
			double from = 0;
			if (!source->again() || !source->go_on(from)) break;
		}
		std::vector<const std::vector<float>*> pieces;
		for (const std::vector<float>& p : parts) {
			pieces.push_back(&p);
			result.blocks.insert(result.blocks.end(), p.begin(), p.end());
		}
		result.ok = true;
		result.lufs = LoudnessMeter::integrated(pieces);
	} catch (const std::exception& e) {
		result.problem = e.what();
	}
	return result;
}

}  // namespace arietta
