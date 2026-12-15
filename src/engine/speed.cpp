// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/speed.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

#include "engine/processor.h"

#if ARIETTA_HAVE_RUBBERBAND
#include <rubberband/RubberBandStretcher.h>
#endif

namespace arietta {

SpeedSetting SpeedSetting::held() const {
	SpeedSetting s = *this;
	s.speed = std::isfinite(s.speed) ? std::clamp(s.speed, kLowest, kHighest) : 1.0;
	s.semitones = std::isfinite(s.semitones) ? std::clamp(s.semitones, -kMostSemitones, kMostSemitones) : 0.0;
	return s;
}

namespace {

std::string number(double x) {
	char text[32];
	std::snprintf(text, sizeof text, "%.2f", x);
	std::string s = text;
	while (s.back() == '0') s.pop_back();
	if (s.back() == '.') s.pop_back();
	return s;
}

}  // namespace

std::string SpeedSetting::words() const {
	std::string text;
	if (speed != 1.0) text = "played at " + number(speed) + " times its speed";
	if (semitones != 0) {
		const double n = std::fabs(semitones);
		const std::string pitch = number(n) + (n == 1 ? " semitone " : " semitones ") + (semitones > 0 ? "higher" : "lower");
		text += text.empty() ? pitch + ", at its own speed" : ", " + pitch;
	} else if (!text.empty()) {
		text += ", at its own pitch";
	}
	return text + " (Rubber Band)";
}

bool is_talk(const std::string& path, const std::string& genre) {
	const auto lower = [](std::string s) {
		for (size_t i = 0; i < s.size(); ++i) {
			if (s[i] >= 'A' && s[i] <= 'Z') s[i] = (char)(s[i] - 'A' + 'a');
			else if ((unsigned char)s[i] == 0xC3 && i + 1 < s.size() && (unsigned char)s[i + 1] == 0x96) s[++i] = (char)0xB6;   // Ö to ö
		}
		return s;
	};
	const std::string file = lower(path);
	if (file.size() >= 4 && file.compare(file.size() - 4, 4, ".m4b") == 0) return true;
	const std::string g = lower(genre);
	for (const char* word : {"audiobook", "audio book", "podcast", "speech", "spoken", "h\xc3\xb6rbuch", "h\xc3\xb6rspiel", "horbuch", "horspiel", "hoerbuch", "hoerspiel"})
		if (g.find(word) != std::string::npos) return true;
	return false;
}

#if ARIETTA_HAVE_RUBBERBAND

bool speed_available() { return true; }
std::string speed_library() { return "Rubber Band " RUBBERBAND_VERSION; }

namespace {

using RubberBand::RubberBandStretcher;

class SpeedStage final : public Processor {
public:
	const char* kind() const override { return "speed"; }
	SpeedStage(const AudioFormat& pcm, const SpeedSetting& setting) : in_(pcm), out_(pcm), setting_(setting), ratio_(1.0 / setting.speed) {
		out_.pcm = PcmFormat::F32;
		out_.bits = 32;
		begin();
	}
	const AudioFormat& input_format() const override { return in_; }
	const AudioFormat& output_format() const override { return out_; }
	std::string description() const override { return setting_.words(); }
	double time_ratio() const override { return ratio_; }
	size_t held_frames() const override {
		const int64_t due = expected(in_total_);
		return due > out_total_ ? (size_t)(due - out_total_) : 0;
	}

	void process(const uint8_t* in, size_t bytes, std::vector<uint8_t>& out) override {
		const size_t count = pcm_to_doubles(in_, in, bytes, doubles_);
		const size_t frames = count / in_.channels;
		for (size_t done = 0; done < frames;) {
			const size_t n = std::min(kBlock, frames - done);
			for (unsigned c = 0; c < in_.channels; ++c)
				for (size_t i = 0; i < n; ++i) planes_[c][i] = (float)doubles_[(done + i) * in_.channels + c];
			feed(n, false);
			in_total_ += (int64_t)n;
			done += n;
			take(out, expected(in_total_));
		}
	}
	void finish(std::vector<uint8_t>& out) override {
		feed(0, true);
		const int64_t due = expected(in_total_);
		take(out, due);
		// What the stretcher gives at the end is near the length that is due, not always exactly
		// it: silence makes up a few frames that are missing (any beyond are dropped by take()).
		if (out_total_ < due) {
			const size_t missing = (size_t)(due - out_total_);
			const size_t base = out.size();
			out.resize(base + missing * in_.channels * 4, 0);
			out_total_ = due;
		}
		begin();
	}
	void reset() override { begin(); }

private:
	static constexpr size_t kBlock = 1024;

	int64_t expected(int64_t in) const { return (int64_t)std::llround((double)in * ratio_); }

	// Fresh: the stretcher as new, padded as Rubber Band asks, so that what comes out lines up
	// with what went in once the delay it names is passed over.
	void begin() {
		if (!stretcher_) {
			// R3 ("finer") where it has room to spare; above 96 kHz the faster R2, since R3 then runs
			// only about four times as fast as real time on a desktop computer's core (measured:
			// 27 times at 44.1 kHz, 8 at 96, 4 at 176.4 and 192; R2 10 at 192), and twice the speed
			// takes twice that.
			const RubberBandStretcher::Options engine = in_.rate > 96000 ? RubberBandStretcher::OptionEngineFaster : RubberBandStretcher::OptionEngineFiner;
			const RubberBandStretcher::Options options = RubberBandStretcher::OptionProcessRealTime | engine | RubberBandStretcher::OptionChannelsTogether |
			                                             RubberBandStretcher::OptionPitchHighConsistency | RubberBandStretcher::OptionThreadingNever;
			stretcher_ = std::make_unique<RubberBandStretcher>(in_.rate, in_.channels, options, ratio_, std::pow(2.0, setting_.semitones / 12.0));
			stretcher_->setMaxProcessSize(kBlock);
			planes_.assign(in_.channels, std::vector<float>(kBlock));
			ptrs_.resize(in_.channels);
		} else {
			stretcher_->reset();
		}
		in_total_ = out_total_ = 0;
		spare_.clear();
		size_t pad = stretcher_->getPreferredStartPad();
		skip_ = (int64_t)stretcher_->getStartDelay();
		for (auto& plane : planes_) std::fill(plane.begin(), plane.end(), 0.0f);
		while (pad > 0) {
			const size_t n = std::min(pad, kBlock);
			feed(n, false);
			pad -= n;
		}
	}

	void feed(size_t n, bool final) {
		for (unsigned c = 0; c < in_.channels; ++c) ptrs_[c] = planes_[c].data();
		stretcher_->process(ptrs_.data(), n, final);
		// Everything there is, into the spare frames (interleaved), less the delay at the start.
		for (int available; (available = stretcher_->available()) > 0;) {
			const size_t want = (size_t)available;
			if (got_.size() < in_.channels) got_.resize(in_.channels);
			outs_.resize(in_.channels);
			for (unsigned c = 0; c < in_.channels; ++c) {
				if (got_[c].size() < want) got_[c].resize(want);
				outs_[c] = got_[c].data();
			}
			const size_t got = stretcher_->retrieve(outs_.data(), want);
			if (got == 0) break;
			size_t from = 0;
			if (skip_ > 0) {
				from = (size_t)std::min<int64_t>(skip_, (int64_t)got);
				skip_ -= (int64_t)from;
			}
			for (size_t i = from; i < got; ++i)
				for (unsigned c = 0; c < in_.channels; ++c) spare_.push_back(got_[c][i]);
		}
	}

	// Hands out the frames that are ready, up to `limit` in all since the beginning: never more
	// than the input so far is due, so the length comes out exact.
	void take(std::vector<uint8_t>& out, int64_t limit) {
		const size_t ready = spare_.size() / in_.channels;
		const size_t n = (size_t)std::max<int64_t>(0, std::min<int64_t>((int64_t)ready, limit - out_total_));
		if (n > 0) {
			const size_t base = out.size();
			out.resize(base + n * in_.channels * 4);
			std::memcpy(out.data() + base, spare_.data(), n * in_.channels * 4);
			spare_.erase(spare_.begin(), spare_.begin() + (long)(n * in_.channels));
			out_total_ += (int64_t)n;
		}
	}

	AudioFormat in_, out_;
	SpeedSetting setting_;
	double ratio_;
	std::unique_ptr<RubberBandStretcher> stretcher_;
	std::vector<std::vector<float>> planes_, got_;
	std::vector<float*> ptrs_, outs_;
	std::vector<double> doubles_;
	std::vector<float> spare_;
	int64_t in_total_ = 0, out_total_ = 0, skip_ = 0;
};

}  // namespace

std::unique_ptr<Processor> make_speed(const AudioFormat& pcm, const SpeedSetting& setting) {
	if (!setting.on() || pcm.kind != SampleKind::PCM || pcm.rate == 0 || pcm.channels == 0) return nullptr;
	return std::make_unique<SpeedStage>(pcm, setting.held());
}

#else

bool speed_available() { return false; }
std::string speed_library() { return {}; }
std::unique_ptr<Processor> make_speed(const AudioFormat&, const SpeedSetting&) { return nullptr; }

#endif

}  // namespace arietta
