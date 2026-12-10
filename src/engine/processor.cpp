// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/deemphasis.h"
#include "engine/processor.h"

#include "engine/correction.h"
#include "engine/crossfeed.h"
#include "engine/voice.h"
#include "engine/eq.h"
#include "engine/processing.h"

#include <cmath>
#include <cstdio>
#include <cstring>

#include "engine/device_caps.h"
#include "engine/dither.h"
#include "engine/downmix.h"
#include "engine/dsd_to_pcm.h"
#include "engine/pcm_to_dsd.h"
#include "engine/resampler.h"
#include "engine/speed.h"

namespace arietta {

// Interleaved PCM in any of our formats as doubles (full scale = 1.0). Returns the number of samples.
size_t pcm_to_doubles(const AudioFormat& f, const uint8_t* in, size_t bytes, std::vector<double>& out) {
	const size_t frame = f.frame_bytes();
	if (frame == 0) return 0;
	const size_t count = bytes / frame * f.channels;
	out.resize(count);
	switch (f.pcm) {
	case PcmFormat::S16:
		for (size_t i = 0; i < count; ++i) {
			int16_t v;
			std::memcpy(&v, in + i * 2, 2);
			out[i] = v / 32768.0;
		}
		break;
	case PcmFormat::S32:
		for (size_t i = 0; i < count; ++i) {
			int32_t v;
			std::memcpy(&v, in + i * 4, 4);
			out[i] = v / 2147483648.0;
		}
		break;
	case PcmFormat::F32:
		for (size_t i = 0; i < count; ++i) {
			float v;
			std::memcpy(&v, in + i * 4, 4);
			out[i] = v;
		}
		break;
	}
	return count;
}

namespace {

class DsdToPcmProcessor final : public Processor {
public:
	DsdToPcmProcessor(const AudioFormat& dsd, uint32_t out_rate, const DsdConversion& choice)
		: in_(dsd), choice_(choice), converter_(dsd.channels, dsd.rate, DsdToPcm::Options::of(choice, out_rate)) {
		out_.kind = SampleKind::PCM;
		out_.rate = converter_.out_rate();
		out_.channels = dsd.channels;
		out_.layout = dsd.layout;
		out_.pcm = PcmFormat::F32;
		out_.bits = 32;
	}
	bool valid() const { return converter_.valid(); }
	const AudioFormat& input_format() const override { return in_; }
	const AudioFormat& output_format() const override { return out_; }
	// The converter's output is as long as its input, to the sample; what has gone in and not
	// come out yet is what it holds.
	size_t held_frames() const override {
		const uint64_t due = fed_bits_ * out_.rate / in_.rate;
		return due > given_ ? (size_t)(due - given_) : 0;
	}
	std::string description() const override {
		char buf[200];
		std::snprintf(buf, sizeof buf, "DSD%u converted to %.1f kHz PCM by Arietta (flat to %.0f kHz, nothing above %.0f kHz%s)",
		              dsd_multiple(in_.rate), out_.rate / 1000.0, converter_.pass_hz() / 1000.0, converter_.stop_hz() / 1000.0,
		              choice_.gain_db > 0.05 ? ", 6 dB up: the reference level at full scale" : "");
		return buf;
	}
	void process(const uint8_t* in, size_t bytes, std::vector<uint8_t>& out) override {
		samples_.clear();
		converter_.process(in, bytes, samples_);
		fed_bits_ += (uint64_t)(bytes / in_.channels) * 8;
		given_ += samples_.size() / out_.channels;
		append(out);
	}
	void finish(std::vector<uint8_t>& out) override {
		samples_.clear();
		converter_.finish(samples_);
		append(out);
		over_ += converter_.over_full_scale();
		converter_.reset();
		fed_bits_ = given_ = 0;
	}
	void reset() override {
		over_ += converter_.over_full_scale();
		converter_.reset();
		fed_bits_ = given_ = 0;
	}
	std::string report() override {
		const uint64_t over = over_ + converter_.over_full_scale();
		if (over == reported_) return {};
		const uint64_t fresh = over - reported_;
		reported_ = over;
		return std::to_string(fresh) + " sample(s) went above full scale in the conversion from DSD" +
		       (choice_.gain_db > 0.05 ? std::string(" (6 dB up): at full volume they are cut off at the device") : std::string());
	}

private:
	void append(std::vector<uint8_t>& out) {
		const size_t base = out.size();
		out.resize(base + samples_.size() * sizeof(float));
		std::memcpy(out.data() + base, samples_.data(), samples_.size() * sizeof(float));
	}
	AudioFormat in_, out_;
	DsdConversion choice_;
	DsdToPcm converter_;
	std::vector<float> samples_;
	uint64_t over_ = 0, reported_ = 0;
	uint64_t fed_bits_ = 0, given_ = 0;            // DSD samples per channel put in, frames given out, since the stream began
};

class BitReducer final : public Processor {
public:
	BitReducer(const AudioFormat& pcm, unsigned bits) : in_(pcm), dither_(pcm.channels, bits, pcm.rate) {
		out_ = pcm;
		out_.pcm = dither_.bits() <= 16 ? PcmFormat::S16 : PcmFormat::S32;
		out_.bits = dither_.bits();
	}
	const AudioFormat& input_format() const override { return in_; }
	const AudioFormat& output_format() const override { return out_; }
	std::string description() const override {
		const std::string source = in_.pcm == PcmFormat::F32 ? "float audio" : std::to_string(significant_bits(in_)) + "-bit audio";
		return source + " reduced to " + std::to_string(out_.bits) + (dither_.shaped() ? " bits with noise-shaped dither by Arietta" : " bits with dither by Arietta");
	}
	bool shapes() const override { return dither_.shaped(); }
	void process(const uint8_t* in, size_t bytes, std::vector<uint8_t>& out) override {
		const size_t count = pcm_to_doubles(in_, in, bytes, work_);
		if (count == 0) return;
		ints_.resize(count);
		dither_.process(work_.data(), count / in_.channels, ints_.data());
		const size_t base = out.size();
		if (out_.pcm == PcmFormat::S16) {
			const unsigned shift = 16 - out_.bits;
			out.resize(base + count * 2);
			for (size_t i = 0; i < count; ++i) {
				const int16_t v = (int16_t)(ints_[i] * (1 << shift));
				std::memcpy(out.data() + base + i * 2, &v, 2);
			}
		} else {
			const unsigned shift = 32 - out_.bits;
			out.resize(base + count * 4);
			for (size_t i = 0; i < count; ++i) {
				const int32_t v = (int32_t)((uint32_t)ints_[i] << shift);
				std::memcpy(out.data() + base + i * 4, &v, 4);
			}
		}
	}
	void finish(std::vector<uint8_t>&) override {}
	void reset() override {}
	std::string report() override {
		if (dither_.clipped() == reported_) return {};
		const uint64_t fresh = dither_.clipped() - reported_;
		reported_ = dither_.clipped();
		return std::to_string(fresh) + " sample(s) were at or beyond full scale and were clipped in the reduction to " +
		       std::to_string(out_.bits) + " bits";
	}

private:
	AudioFormat in_, out_;
	Dither dither_;
	std::vector<double> work_;
	std::vector<int32_t> ints_;
	uint64_t reported_ = 0;
};

class ResamplerProcessor final : public Processor {
public:
	ResamplerProcessor(const AudioFormat& pcm, uint32_t out_rate, ResampleFilter filter)
		: in_(pcm), resampler_(pcm.channels, pcm.rate, out_rate, Resampler::options_for(filter, out_rate > pcm.rate)) {
		out_ = pcm;
		out_.rate = out_rate;
		out_.pcm = PcmFormat::F32;
		out_.bits = 32;
	}
	bool valid() const { return resampler_.valid(); }
	const AudioFormat& input_format() const override { return in_; }
	const AudioFormat& output_format() const override { return out_; }
	size_t held_frames() const override { return resampler_.held(); }
	std::string description() const override {
		char buf[160];
		std::snprintf(buf, sizeof buf, "%.1f kHz resampled to %.1f kHz by Arietta (flat to %.1f kHz, nothing above %.1f kHz%s)",
		              in_.rate / 1000.0, out_.rate / 1000.0, resampler_.pass_hz() / 1000.0, resampler_.stop_hz() / 1000.0,
		              resampler_.minimum_phase() ? ", no ringing before a sound" : "");
		return buf;
	}
	void process(const uint8_t* in, size_t bytes, std::vector<uint8_t>& out) override {
		const size_t count = pcm_to_doubles(in_, in, bytes, work_);
		if (count == 0) return;
		samples_.clear();
		resampler_.process(work_.data(), count / in_.channels, samples_);
		append(out);
	}
	void finish(std::vector<uint8_t>& out) override {
		samples_.clear();
		resampler_.finish(samples_);
		append(out);
		over_ += resampler_.over_full_scale();
		resampler_.reset();
	}
	void reset() override {
		over_ += resampler_.over_full_scale();
		resampler_.reset();
	}
	std::string report() override {
		const uint64_t over = over_ + resampler_.over_full_scale();
		if (over == reported_) return {};
		const uint64_t fresh = over - reported_;
		reported_ = over;
		return std::to_string(fresh) + " sample(s) went above full scale after resampling (peaks between the samples of a loud master)";
	}

private:
	void append(std::vector<uint8_t>& out) {
		const size_t base = out.size();
		out.resize(base + samples_.size() * sizeof(float));
		std::memcpy(out.data() + base, samples_.data(), samples_.size() * sizeof(float));
	}
	AudioFormat in_, out_;
	Resampler resampler_;
	std::vector<double> work_;
	std::vector<float> samples_;
	uint64_t over_ = 0, reported_ = 0;
};

class ChainProcessor final : public Processor {
public:
	ChainProcessor(std::unique_ptr<Processor> first, std::unique_ptr<Processor> second) : first_(std::move(first)), second_(std::move(second)) {}
	const AudioFormat& input_format() const override { return first_->input_format(); }
	const AudioFormat& output_format() const override { return second_->output_format(); }
	std::string description() const override {
		const std::string a = first_->description(), b = second_->description();
		return a.empty() ? b : b.empty() ? a : a + "; " + b;
	}
	void describe(std::vector<std::string>& stages) const override {
		first_->describe(stages);
		second_->describe(stages);
	}
	bool shapes() const override { return first_->shapes() || second_->shapes(); }
	void process(const uint8_t* in, size_t bytes, std::vector<uint8_t>& out) override {
		between_.clear();
		first_->process(in, bytes, between_);
		if (!between_.empty()) second_->process(between_.data(), between_.size(), out);
	}
	// What the first stage still holds comes out of the second one later still: counted in the
	// frames the second one gives out (more or fewer than it takes in, if it changes the rate).
	size_t held_frames() const override {
		// (A frame of DSD is eight samples: a byte for each channel.)
		const auto frames_a_second = [](const AudioFormat& f) -> uint64_t { return f.kind == SampleKind::DSD ? f.rate / 8 : f.rate; };
		const uint64_t in = frames_a_second(second_->input_format()), out = frames_a_second(second_->output_format());
		const uint64_t first = first_->held_frames();
		const double ratio = second_->time_ratio();
		const uint64_t through = in != 0 && in != out ? first * out / in : first;
		return (size_t)(ratio == 1.0 ? through : (uint64_t)std::llround((double)through * ratio)) + second_->held_frames();
	}
	double time_ratio() const override { return first_->time_ratio() * second_->time_ratio(); }
	void set_level(double factor, bool glide, size_t after) override {
		first_->set_level(factor, glide, after);
		second_->set_level(factor, glide, after + first_->held_frames());
	}
	void finish(std::vector<uint8_t>& out) override {
		between_.clear();
		first_->finish(between_);
		if (!between_.empty()) second_->process(between_.data(), between_.size(), out);
		second_->finish(out);
	}
	void reset() override {
		first_->reset();
		second_->reset();
	}
	std::string report() override {
		const std::string a = first_->report(), b = second_->report();
		return a.empty() ? b : b.empty() ? a : a + "; " + b;
	}

private:
	std::unique_ptr<Processor> first_, second_;
	std::vector<uint8_t> between_;
};

}  // namespace

std::unique_ptr<Processor> make_resampler(const AudioFormat& pcm, uint32_t out_rate) { return make_resampler(pcm, out_rate, ResampleFilter::Sharp); }

std::unique_ptr<Processor> make_resampler(const AudioFormat& pcm, uint32_t out_rate, ResampleFilter filter) {
	if (pcm.kind != SampleKind::PCM || pcm.channels == 0) return nullptr;
	auto p = std::make_unique<ResamplerProcessor>(pcm, out_rate, filter);
	if (!p->valid()) return nullptr;
	return p;
}

unsigned significant_bits(const AudioFormat& pcm) {
	return pcm.pcm == PcmFormat::S16 ? 16 : pcm.pcm == PcmFormat::F32 ? 24 : pcm.bits;
}

std::unique_ptr<Processor> make_bit_reducer(const AudioFormat& pcm, unsigned bits) {
	if (pcm.kind != SampleKind::PCM || pcm.channels == 0 || bits < 8 || bits > 24) return nullptr;
	if (bits >= significant_bits(pcm)) return nullptr;
	return std::make_unique<BitReducer>(pcm, bits);
}

std::unique_ptr<Processor> make_whole_numbers(const AudioFormat& pcm, unsigned bits) {
	if (pcm.kind != SampleKind::PCM || pcm.channels == 0 || bits < 8 || bits > 24) return nullptr;
	if (pcm.pcm == PcmFormat::F32) return std::make_unique<BitReducer>(pcm, bits);
	return make_bit_reducer(pcm, bits);
}

namespace {

class Arranger final : public Processor {
public:
	Arranger(const AudioFormat& in, const LayoutPlan& plan) : in_(in), plan_(plan) {
		out_ = in;
		out_.channels = plan.channels;
		out_.layout = plan.layout;
		sample_ = in.kind == SampleKind::DSD ? 1 : in.frame_bytes() / in.channels;
	}
	const AudioFormat& input_format() const override { return in_; }
	const AudioFormat& output_format() const override { return out_; }
	std::string description() const override {
		const std::string from = layout_name(in_.speakers(), in_.channels);
		switch (plan_.how) {
		case LayoutPlan::How::MonoOnBoth: return "one channel, sent to the left and the right loudspeaker alike";
		case LayoutPlan::How::Placed:
			return from + " placed among the device's " + std::to_string(plan_.channels) + " channels (the others stay silent)";
		default: return "channels put in the device's order";
		}
	}
	void process(const uint8_t* in, size_t bytes, std::vector<uint8_t>& out) override {
		carry_.insert(carry_.end(), in, in + bytes);
		const size_t in_frame = sample_ * in_.channels, out_frame = sample_ * out_.channels;
		const size_t frames = carry_.size() / in_frame;
		const size_t at = out.size();
		out.resize(at + frames * out_frame, in_.silence_byte());
		for (size_t f = 0; f < frames; ++f) {
			const uint8_t* src = carry_.data() + f * in_frame;
			uint8_t* dst = out.data() + at + f * out_frame;
			for (uint32_t d = 0; d < out_.channels; ++d)
				if (plan_.source[d] >= 0) std::memcpy(dst + d * sample_, src + (size_t)plan_.source[d] * sample_, sample_);
		}
		carry_.erase(carry_.begin(), carry_.begin() + (ptrdiff_t)(frames * in_frame));
	}
	void finish(std::vector<uint8_t>&) override { carry_.clear(); }
	void reset() override { carry_.clear(); }

private:
	AudioFormat in_, out_;
	LayoutPlan plan_;
	size_t sample_ = 1;
	std::vector<uint8_t> carry_;
};

}  // namespace

namespace {

class Downmixer final : public Processor {
public:
	Downmixer(const AudioFormat& pcm, const DeviceLayout& target, MixMatrix matrix, const MixLevels& levels)
		: in_(pcm), matrix_(std::move(matrix)), levels_(levels) {
		out_ = pcm;
		out_.channels = target.channels;
		out_.layout = target.speakers;
		out_.pcm = PcmFormat::F32;
		out_.bits = 32;
	}
	const AudioFormat& input_format() const override { return in_; }
	const AudioFormat& output_format() const override { return out_; }
	std::string description() const override {
		std::string notes = matrix_.lfe_dropped ? "without the bass effects channel" : matrix_.lfe_mixed ? "with the bass effects channel" : "";
		const auto add = [&](const std::string& note) { notes += (notes.empty() ? "" : ", ") + note; };
		// Levels other than the usual ones are said where they matter for these channels.
		const auto holds = [&](std::initializer_list<Channel> any) {
			for (uint32_t i = 0; i < in_.channels && i < kMaxChannels; ++i)
				for (Channel c : any)
					if (in_.speakers()[i] == c) return true;
			return false;
		};
		char level[64];
		if (levels_.centre_db != -3 && holds({Channel::FC})) {
			std::snprintf(level, sizeof level, "the centre at %.1f dB", levels_.centre_db);
			add(level);
		}
		if (levels_.surround_db != -3 && holds({Channel::SL, Channel::SR, Channel::BL, Channel::BR, Channel::BC})) {
			if (levels_.surround_db <= -90) add("the surrounds left out");
			else {
				std::snprintf(level, sizeof level, "the surrounds at %.1f dB", levels_.surround_db);
				add(level);
			}
		}
		if (matrix_.lowered_db > 0.05) {
			char lowered[48];
			std::snprintf(lowered, sizeof lowered, "%.1f dB lower so that it cannot clip", matrix_.lowered_db);
			notes += (notes.empty() ? "" : ", ") + std::string(lowered);
		}
		return layout_name(in_.speakers(), in_.channels) + " mixed down to " + layout_name(out_.layout, out_.channels) + " by Arietta" +
		       (notes.empty() ? "" : " (" + notes + ")");
	}
	void process(const uint8_t* in, size_t bytes, std::vector<uint8_t>& out) override {
		const size_t count = pcm_to_doubles(in_, in, bytes, work_);
		const size_t frames = count / in_.channels;
		const size_t base = out.size();
		out.resize(base + frames * out_.channels * 4);
		for (size_t f = 0; f < frames; ++f) {
			const double* x = work_.data() + f * in_.channels;
			for (uint32_t o = 0; o < out_.channels; ++o) {
				double sum = 0;
				for (uint32_t i = 0; i < in_.channels; ++i) sum += matrix_.at(o, i) * x[i];
				const auto v = (float)sum;
				std::memcpy(out.data() + base + (f * out_.channels + o) * 4, &v, 4);
			}
		}
	}
	void finish(std::vector<uint8_t>&) override {}
	void reset() override {}

private:
	AudioFormat in_, out_;
	MixMatrix matrix_;
	MixLevels levels_;
	std::vector<double> work_;
};

}  // namespace

namespace {

// Each track at a level of its own. The level changes at the sample the player names, at once or
// over ten milliseconds; in between, every sample is multiplied by the same number.
class Leveller final : public Processor {
public:
	explicit Leveller(const AudioFormat& pcm) : in_(pcm), out_(pcm), glide_frames_(std::max<uint32_t>(1, pcm.rate / 100)) {
		out_.pcm = PcmFormat::F32;
		out_.bits = 32;
	}
	const AudioFormat& input_format() const override { return in_; }
	const AudioFormat& output_format() const override { return out_; }
	std::string description() const override { return {}; }
	void describe(std::vector<std::string>& stages) const override { stages.push_back(kLevelStage); }
	void set_level(double factor, bool glide, size_t after) override {
		if (frames_ == 0 && changes_.empty()) {
			// Nothing has gone through yet: this is the level from the first sample on.
			gain_ = target_ = factor;
			gliding_ = 0;
			return;
		}
		changes_.push_back({after, factor, glide});
	}
	void process(const uint8_t* in, size_t bytes, std::vector<uint8_t>& out) override {
		const size_t count = pcm_to_doubles(in_, in, bytes, work_);
		const size_t frames = count / in_.channels;
		const size_t base = out.size();
		out.resize(base + count * 4);
		for (size_t f = 0; f < frames; ++f) {
			while (!changes_.empty() && changes_.front().after == 0) {
				const Change& c = changes_.front();
				target_ = c.factor;
				if (c.glide) {
					gliding_ = glide_frames_;
					step_ = (target_ - gain_) / glide_frames_;
				} else {
					gain_ = target_;
					gliding_ = 0;
				}
				changes_.erase(changes_.begin());
			}
			for (Change& c : changes_) --c.after;
			for (uint32_t c = 0; c < in_.channels; ++c) {
				const auto v = (float)(work_[f * in_.channels + c] * gain_);
				std::memcpy(out.data() + base + (f * in_.channels + c) * 4, &v, 4);
			}
			if (gliding_ > 0) {
				gain_ += step_;
				if (--gliding_ == 0) gain_ = target_;
			}
		}
		frames_ += frames;
	}
	void finish(std::vector<uint8_t>&) override { settle(); }
	void reset() override { settle(); }

private:
	struct Change {
		size_t after;
		double factor;
		bool glide;
	};
	// The stream is over or cut: whatever was last asked for is the level, and what comes next
	// begins a new count.
	void settle() {
		if (!changes_.empty()) target_ = changes_.back().factor;
		gain_ = target_;
		gliding_ = 0;
		changes_.clear();
		frames_ = 0;
	}
	AudioFormat in_, out_;
	uint32_t glide_frames_;
	double gain_ = 1.0, target_ = 1.0, step_ = 0;
	uint32_t gliding_ = 0;
	uint64_t frames_ = 0;
	std::vector<Change> changes_;
	std::vector<double> work_;
};

}  // namespace

namespace {

// Counts what a stage gives out above full scale and says it once per track: where a stage
// raises anything it also plays lower to make room, but that is worked out for steady tones, and
// music can do more.
class OverWatch {
public:
	void look(float v) {
		if (v > 1.0f || v < -1.0f) ++over_;
	}
	std::string report(const char* behind) {
		if (over_ == reported_) return {};
		const uint64_t fresh = over_ - reported_;
		reported_ = over_;
		return std::to_string(fresh) + " sample(s) went above full scale behind " + behind + ": at full volume they are cut off at the device";
	}

private:
	uint64_t over_ = 0, reported_ = 0;
};

class EqualiserStage final : public Processor {
public:
	EqualiserStage(const AudioFormat& pcm, std::shared_ptr<const EqProfile> profile) : in_(pcm), out_(pcm), profile_(std::move(profile)), eq_(*profile_, pcm.rate, pcm.channels) {
		out_.pcm = PcmFormat::F32;
		out_.bits = 32;
	}
	const AudioFormat& input_format() const override { return in_; }
	const AudioFormat& output_format() const override { return out_; }
	std::string description() const override {
		char said[320];
		const std::string name = profile_->name.empty() ? std::string() : "\"" + profile_->name + "\", ";
		if (eq_.headroom_db() < -0.05)
			std::snprintf(said, sizeof said, "equalised by Arietta (%s%zu filter%s, %.1f dB lower so that what it raises cannot clip)", name.c_str(), eq_.bands(), eq_.bands() == 1 ? "" : "s",
			              -eq_.headroom_db());
		else std::snprintf(said, sizeof said, "equalised by Arietta (%s%zu filter%s)", name.c_str(), eq_.bands(), eq_.bands() == 1 ? "" : "s");
		return said;
	}
	void process(const uint8_t* in, size_t bytes, std::vector<uint8_t>& out) override {
		const size_t count = pcm_to_doubles(in_, in, bytes, work_);
		eq_.process(work_.data(), count / in_.channels);
		const size_t base = out.size();
		out.resize(base + count * 4);
		for (size_t i = 0; i < count; ++i) {
			const auto v = (float)work_[i];
			over_.look(v);
			std::memcpy(out.data() + base + i * 4, &v, 4);
		}
	}
	// A filter rings on after its input ends; what is left of that at the end of a stream is far
	// below anything heard and is not played out.
	void finish(std::vector<uint8_t>&) override { eq_.reset(); }
	void reset() override { eq_.reset(); }
	std::string report() override { return over_.report("the equaliser"); }

private:
	AudioFormat in_, out_;
	std::shared_ptr<const EqProfile> profile_;
	Equaliser eq_;
	std::vector<double> work_;
	OverWatch over_;
};

}  // namespace

std::unique_ptr<Processor> make_equaliser(const AudioFormat& pcm, std::shared_ptr<const EqProfile> profile) {
	if (!profile || profile->idle() || pcm.kind != SampleKind::PCM || pcm.channels == 0 || pcm.rate == 0) return nullptr;
	return std::make_unique<EqualiserStage>(pcm, std::move(profile));
}

namespace {

class CorrectionStage final : public Processor {
public:
	CorrectionStage(const AudioFormat& pcm, std::shared_ptr<const Correction> correction, std::shared_ptr<const Correction::Ready> ready)
		: in_(pcm), out_(pcm), correction_(std::move(correction)), ready_(std::move(ready)), convolver_(ready_->plan, pcm.channels) {
		out_.pcm = PcmFormat::F32;
		out_.bits = 32;
	}
	const AudioFormat& input_format() const override { return in_; }
	const AudioFormat& output_format() const override { return out_; }
	std::string description() const override {
		char part[160];
		std::string said = "correction filter applied by Arietta (";
		if (!correction_->name.empty()) said += "\"" + correction_->name + "\", ";
		std::snprintf(part, sizeof part, "%zu point%s", ready_->points, ready_->points == 1 ? "" : "s");
		said += part;
		if (ready_->made_for != in_.rate) {
			std::snprintf(part, sizeof part, ", made for %.1f kHz and brought to %.1f kHz", ready_->made_for / 1000.0, in_.rate / 1000.0);
			said += part;
			if (ready_->top_hz > 0) {
				std::snprintf(part, sizeof part, " so that nothing above %.1f kHz comes through", ready_->top_hz / 1000.0);
				said += part;
			}
		}
		if (ready_->lowered_db < -0.05) {
			std::snprintf(part, sizeof part, ", %.1f dB lower so that what it raises cannot clip", -ready_->lowered_db);
			said += part;
		}
		return said + ")";
	}
	size_t held_frames() const override { return convolver_.held(); }
	void process(const uint8_t* in, size_t bytes, std::vector<uint8_t>& out) override {
		const size_t count = pcm_to_doubles(in_, in, bytes, work_);
		done_.clear();
		convolver_.process(work_.data(), count / in_.channels, done_);
		append(out);
	}
	void finish(std::vector<uint8_t>& out) override {
		done_.clear();
		convolver_.finish(done_);
		append(out);
	}
	void reset() override { convolver_.reset(); }
	std::string report() override { return over_.report("the correction filter"); }

private:
	void append(std::vector<uint8_t>& out) {
		const size_t base = out.size();
		out.resize(base + done_.size() * 4);
		for (size_t i = 0; i < done_.size(); ++i) {
			const auto v = (float)done_[i];
			over_.look(v);
			std::memcpy(out.data() + base + i * 4, &v, 4);
		}
	}
	AudioFormat in_, out_;
	std::shared_ptr<const Correction> correction_;
	std::shared_ptr<const Correction::Ready> ready_;
	Convolver convolver_;
	std::vector<double> work_, done_;
	OverWatch over_;
};

class CrossfeedStage final : public Processor {
public:
	CrossfeedStage(const AudioFormat& pcm, const CrossfeedSetting& setting) : in_(pcm), out_(pcm), setting_(setting), feed_(setting, pcm.rate) {
		out_.pcm = PcmFormat::F32;
		out_.bits = 32;
	}
	const AudioFormat& input_format() const override { return in_; }
	const AudioFormat& output_format() const override { return out_; }
	std::string description() const override {
		char said[200];
		std::snprintf(said, sizeof said, "crossfeed by Arietta (%s%.0f Hz, %.1f dB; played %.1f dB lower to make room for it)", setting_.name.empty() ? "" : (setting_.name + ": ").c_str(), setting_.hz,
		              setting_.db, -feed_.lowered_db());
		return said;
	}
	void process(const uint8_t* in, size_t bytes, std::vector<uint8_t>& out) override {
		const size_t count = pcm_to_doubles(in_, in, bytes, work_);
		feed_.process(work_.data(), count / 2);
		const size_t base = out.size();
		out.resize(base + count * 4);
		for (size_t i = 0; i < count; ++i) {
			const auto v = (float)work_[i];
			over_.look(v);
			std::memcpy(out.data() + base + i * 4, &v, 4);
		}
	}
	void finish(std::vector<uint8_t>&) override { feed_.reset(); }
	void reset() override { feed_.reset(); }
	std::string report() override { return over_.report("the crossfeed"); }

private:
	AudioFormat in_, out_;
	CrossfeedSetting setting_;
	Crossfeed feed_;
	std::vector<double> work_;
	OverWatch over_;
};

class VoiceStage final : public Processor {
public:
	explicit VoiceStage(const AudioFormat& pcm) : in_(pcm), out_(pcm), voice_(pcm.rate) {
		out_.pcm = PcmFormat::F32;
		out_.bits = 32;
	}
	const AudioFormat& input_format() const override { return in_; }
	const AudioFormat& output_format() const override { return out_; }
	std::string description() const override {
		char said[300];
		std::snprintf(said, sizeof said,
		              "the voice made quieter by Arietta (what is the same in both channels taken out between %.0f Hz and %.0f kHz, frequency by frequency; "
		              "what is placed to one side stays, whatever else is in the middle there goes too)",
		              VoiceQuieter::kLowHz, VoiceQuieter::kHighHz / 1000);
		return said;
	}
	void process(const uint8_t* in, size_t bytes, std::vector<uint8_t>& out) override {
		const size_t count = pcm_to_doubles(in_, in, bytes, work_);
		made_.clear();
		voice_.process(work_.data(), count / 2, made_);
		put(out);
	}
	void finish(std::vector<uint8_t>& out) override {
		made_.clear();
		voice_.finish(made_);
		put(out);
	}
	void reset() override { voice_.reset(); }
	size_t held_frames() const override { return voice_.held(); }
	std::string report() override { return over_.report("making the voice quieter"); }

private:
	void put(std::vector<uint8_t>& out) {
		const size_t base = out.size();
		out.resize(base + made_.size() * 4);
		for (size_t i = 0; i < made_.size(); ++i) {
			const auto v = (float)made_[i];
			over_.look(v);
			std::memcpy(out.data() + base + i * 4, &v, 4);
		}
	}
	AudioFormat in_, out_;
	VoiceQuieter voice_;
	std::vector<double> work_, made_;
	OverWatch over_;
};

}  // namespace

namespace {

class PcmToDsdStage final : public Processor {
public:
	PcmToDsdStage(const AudioFormat& pcm, uint32_t dsd_rate, unsigned order, ResampleFilter filter) : in_(pcm), converter_(pcm.channels, pcm.rate, dsd_rate, options_for(order, filter)) {
		out_.kind = SampleKind::DSD;
		out_.rate = dsd_rate;
		out_.channels = pcm.channels;
		out_.layout = pcm.layout;
		out_.bits = 1;
	}
	static PcmToDsd::Options options_for(unsigned order, ResampleFilter filter) {
		PcmToDsd::Options o;
		o.order = order;
		o.filter = filter;
		return o;
	}
	bool valid() const { return converter_.valid(); }
	const AudioFormat& input_format() const override { return in_; }
	const AudioFormat& output_format() const override { return out_; }
	std::string description() const override {
		char said[320];
		std::snprintf(said, sizeof said, "%.1f kHz PCM made into DSD%u by Arietta (full scale at the DSD reference level, flat to %.1f kHz%s, a modulator of order %u that keeps its noise out of the band below %.0f kHz)",
		              in_.rate / 1000.0, dsd_multiple(out_.rate), converter_.pass_hz() / 1000.0, converter_.minimum_phase() ? " with no ringing before a sound" : "", converter_.design().order,
		              converter_.band_hz() / 1000.0);
		return said;
	}
	size_t held_frames() const override { return converter_.held(); }
	void process(const uint8_t* in, size_t bytes, std::vector<uint8_t>& out) override {
		const size_t count = pcm_to_doubles(in_, in, bytes, work_);
		converter_.process(work_.data(), count / in_.channels, out);
	}
	void finish(std::vector<uint8_t>& out) override { converter_.finish(out); }
	void reset() override { converter_.reset(); }
	std::string report() override {
		std::string said;
		if (const uint64_t rounded = converter_.rounded_off(); rounded != rounded_) {
			said = std::to_string(rounded - rounded_) + " sample(s) were louder than DSD can carry and were rounded off";
			rounded_ = rounded;
		}
		if (const uint64_t overloads = converter_.overloads(); overloads != overloads_) {
			said += (said.empty() ? "" : "; ") + std::to_string(overloads - overloads_) + " time(s) the modulator that makes the DSD was driven too hard and distorted for a moment";
			overloads_ = overloads;
		}
		return said;
	}

private:
	AudioFormat in_, out_;
	PcmToDsd converter_;
	std::vector<double> work_;
	uint64_t rounded_ = 0, overloads_ = 0;
};

}  // namespace

std::unique_ptr<Processor> make_pcm_to_dsd(const AudioFormat& pcm, uint32_t dsd_rate, unsigned order) { return make_pcm_to_dsd(pcm, dsd_rate, order, ResampleFilter::Sharp); }

std::unique_ptr<Processor> make_pcm_to_dsd(const AudioFormat& pcm, uint32_t dsd_rate, unsigned order, ResampleFilter filter) {
	if (pcm.kind != SampleKind::PCM || pcm.channels == 0 || pcm.channels > kMaxChannels || pcm.rate == 0) return nullptr;
	auto stage = std::make_unique<PcmToDsdStage>(pcm, dsd_rate, order, filter);
	if (!stage->valid()) return nullptr;
	return stage;
}

std::unique_ptr<Processor> make_corrector(const AudioFormat& pcm, std::shared_ptr<const Correction> correction) {
	if (!correction || pcm.kind != SampleKind::PCM || pcm.channels == 0 || pcm.rate == 0 || !correction->fits(pcm.channels)) return nullptr;
	auto ready = correction->ready(pcm.rate);
	if (!ready || !ready->plan) return nullptr;
	return std::make_unique<CorrectionStage>(pcm, std::move(correction), std::move(ready));
}

bool crossfeed_suits(const AudioFormat& audio) {
	if (audio.channels != 2) return false;
	const ChannelLayout speakers = audio.speakers();
	return speakers[0] == Channel::FL && speakers[1] == Channel::FR;
}

std::unique_ptr<Processor> make_crossfeed(const AudioFormat& pcm, const CrossfeedSetting& setting) {
	if (!setting.on() || pcm.kind != SampleKind::PCM || pcm.rate == 0 || !crossfeed_suits(pcm)) return nullptr;
	return std::make_unique<CrossfeedStage>(pcm, setting);
}

std::unique_ptr<Processor> make_voice_quieter(const AudioFormat& pcm, bool on) {
	if (!on || pcm.kind != SampleKind::PCM || pcm.rate == 0 || !crossfeed_suits(pcm)) return nullptr;
	return std::make_unique<VoiceStage>(pcm);
}

std::vector<std::string> Processing::at_work_on(const AudioFormat& audio, bool talk) const {
	std::vector<std::string> names;
	if (voice_quieter && crossfeed_suits(audio)) names.push_back("making the voice quieter");
	if (equaliser && !equaliser->idle()) names.push_back("the equaliser");
	if (correction && correction->fits(audio.channels)) names.push_back("the correction filter");
	if (crossfeed.on() && crossfeed_suits(audio)) names.push_back("the crossfeed");
	if (const SpeedSetting& s = speed_for(talk); s.on() && speed_available()) names.push_back(s.speed != 1.0 ? "the change of speed" : "the change of pitch");
	return names;
}

std::string named_with_verb(const std::vector<std::string>& names, const char* one, const char* several) {
	std::string text;
	for (size_t i = 0; i < names.size(); ++i) text += (i == 0 ? "" : i + 1 == names.size() ? " and " : ", ") + names[i];
	return text + " " + (names.size() == 1 ? one : several);
}

std::unique_ptr<Processor> make_leveller(const AudioFormat& pcm) {
	if (pcm.kind != SampleKind::PCM || pcm.channels == 0 || pcm.rate == 0) return nullptr;
	return std::make_unique<Leveller>(pcm);
}

namespace {

class DeemphasisStage final : public Processor {
public:
	DeemphasisStage(const AudioFormat& pcm, const Biquad& filter) : in_(pcm), out_(pcm), f_(filter), state_(pcm.channels) {
		out_.pcm = PcmFormat::F32;
		out_.bits = 32;
	}
	const AudioFormat& input_format() const override { return in_; }
	const AudioFormat& output_format() const override { return out_; }
	std::string description() const override { return "de-emphasis by Arietta (the disc was mastered with pre-emphasis, a treble boost)"; }
	void process(const uint8_t* in, size_t bytes, std::vector<uint8_t>& out) override {
		const size_t count = pcm_to_doubles(in_, in, bytes, work_);
		const size_t base = out.size();
		out.resize(base + count * 4);
		float* y = reinterpret_cast<float*>(out.data() + base);
		const unsigned n = in_.channels;
		for (size_t i = 0; i < count; ++i) {
			State& s = state_[i % n];
			const double x = work_[i];
			const double v = f_.b0 * x + f_.b1 * s.x1 + f_.b2 * s.x2 - f_.a1 * s.y1 - f_.a2 * s.y2;
			s.x2 = s.x1;
			s.x1 = x;
			s.y2 = s.y1;
			s.y1 = v;
			y[i] = (float)v;
			over_.look(y[i]);
		}
	}
	void finish(std::vector<uint8_t>&) override {}
	void reset() override { std::fill(state_.begin(), state_.end(), State{}); }
	std::string report() override { return over_.report("the de-emphasis"); }

private:
	struct State {
		double x1 = 0, x2 = 0, y1 = 0, y2 = 0;
	};
	AudioFormat in_, out_;
	Biquad f_;
	std::vector<State> state_;
	std::vector<double> work_;
	OverWatch over_;
};

}  // namespace

std::unique_ptr<Processor> make_deemphasis(const AudioFormat& pcm) {
	if (pcm.kind != SampleKind::PCM || pcm.channels == 0) return nullptr;
	bool valid = false;
	const Biquad filter = deemphasis_filter(pcm.rate, &valid);
	if (!valid) return nullptr;
	return std::make_unique<DeemphasisStage>(pcm, filter);
}

std::unique_ptr<Processor> make_downmixer(const AudioFormat& pcm, const DeviceLayout& target, const MixLevels& levels) {
	if (pcm.kind != SampleKind::PCM || pcm.channels == 0 || target.channels == 0) return nullptr;
	MixMatrix m = mix_matrix(pcm.speakers(), pcm.channels, target.speakers, target.channels, levels);
	if (!m.valid()) return nullptr;
	return std::make_unique<Downmixer>(pcm, target, std::move(m), levels);
}

std::unique_ptr<Processor> make_arranger(const AudioFormat& in, const LayoutPlan& plan) {
	if (!plan.moves || in.channels == 0 || plan.channels == 0 || plan.channels > kMaxChannels) return nullptr;
	return std::make_unique<Arranger>(in, plan);
}

std::unique_ptr<Processor> make_chain(std::unique_ptr<Processor> first, std::unique_ptr<Processor> second) {
	if (!first) return second;
	if (!second) return first;
	if (!first->output_format().same_stream_format(second->input_format())) return nullptr;
	return std::make_unique<ChainProcessor>(std::move(first), std::move(second));
}

std::unique_ptr<Processor> make_dsd_to_pcm(const AudioFormat& dsd, uint32_t out_rate, const DsdConversion& choice) {
	if (dsd.kind != SampleKind::DSD) return nullptr;
	auto p = std::make_unique<DsdToPcmProcessor>(dsd, out_rate, choice);
	if (!p->valid()) return nullptr;
	return p;
}

}  // namespace arietta
