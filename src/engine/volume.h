// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Volume in software, for the listener who wants a volume control in the player.
//
// It works on the samples as they leave for the device, after the queue of decoded audio, so a
// change is heard at once. At full volume it does nothing at all: the samples pass untouched and the
// path stays bit-perfect. Below that, every sample is multiplied and brought back to the number of
// bits the device takes with dither (see dither.h), so that turning the volume down costs no detail:
// what falls below the last bit stays audible in the noise instead of turning into distortion. A
// change of volume glides over a few milliseconds; a step would click.
//
// The same stage does the reduction to the device's bits when the audio has more of them than the
// device (the player then leaves its own bit reducer out), so there is never more than one dither.
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "engine/audio_format.h"
#include "engine/dither.h"

namespace arietta {

class VolumeKernel {
public:
	// How one sample lies in the buffer (little-endian). Integers have the audio at the top, except
	// S24_LOW: 24 bits at the bottom of 32, the sign carried up.
	enum class Container { S16, S24_3, S24_LOW, S32, F32 };

	// channels, rate: of the stream. audio_bits: the bits the audio really has (24 for float).
	void configure(unsigned channels, uint32_t rate, Container container, unsigned audio_bits);
	// The bits the device takes (16, 24, 32). May change while playing (the device is reopened). 0: not known, taken as 24.
	// What the device's own format takes (0: not known yet, and then nothing is reduced on a guess).
	void set_device_bits(unsigned bits) { device_bits_.store(bits, std::memory_order_relaxed); }
	// The most the way to the device carries exactly (PipeWire's float mixer: 24). Only the grid the
	// samples are brought to while the stage is at work; it never sets the stage to work by itself:
	// at full volume audio the device takes as it is is left alone.
	void set_carry_bits(unsigned bits) { carry_bits_.store(bits, std::memory_order_relaxed); }
	// 1.0 is full volume. Any thread.
	void set_gain(double linear) {
		linear = linear < 0 ? 0 : linear > 1 ? 1 : linear;
		target_.store(linear, std::memory_order_relaxed);
		// What the path line shows must be right from this moment, not from the next buffer on.
		if (linear != 1.0) working_bits_.store(out_bits(), std::memory_order_relaxed);
	}
	double gain() const { return target_.load(std::memory_order_relaxed); }
	// The bits the samples are brought to while the stage is at work; 0 while it leaves them alone.
	unsigned working_bits() const { return reducing() ? out_bits() : working_bits_.load(std::memory_order_relaxed); }
	// Whether its dither is noise-shaped while it is at work (dither.h).
	bool working_shaped() const {
		const unsigned bits = working_bits();
		return bits != 0 && noise_shaping() && Dither::can_shape(bits, rate_.load(std::memory_order_relaxed));
	}
	// True if the audio has more bits than the device takes, so that the stage is at work at full volume too.
	bool reducing() const { return audio_bits_ > taken_bits(); }

	// Fades, for the moments the listener cuts the sound: a pause, a seek, a skip, a stop. A wave cut
	// in mid-swing is a click; over a hundredth of a second it is not. They are part of the same
	// multiplication as the volume and cost nothing while none is under way. Any thread.
	void fade_out() { fade_cmd_.store(1, std::memory_order_relaxed); }     // to silence, from where the level is
	void fade_in() { fade_cmd_.store(2, std::memory_order_relaxed); }      // what comes next starts at silence and comes up
	void fade_reset() { fade_cmd_.store(3, std::memory_order_relaxed); }   // full level at once: what comes next is a beginning
	// A fade-out has arrived at silence (the audio that passes now is turned into digital silence).
	bool silent() const { return silent_.load(std::memory_order_relaxed); }

	// The thread that feeds the device. Returns false if the samples were left as they are.
	// With separate floating input, always write the final integer samples,
	// including at unity. With in-place input, unity remains a byte-exact bypass.
	bool process(uint8_t* data, size_t frames, const uint8_t* input = nullptr, PcmFormat format = PcmFormat::F32);
	// After a pause or a seek: no glide from an old volume.
	void settle() { settle_.store(true, std::memory_order_relaxed); }

private:
	unsigned out_bits() const;
	unsigned taken_bits() const;

	unsigned channels_ = 2, audio_bits_ = 16;
	Container container_ = Container::S32;
	double step_ = 0;                        // how much of the way to the target one frame goes
	double current_ = 1.0;
	std::atomic<double> target_{1.0};
	std::atomic<unsigned> device_bits_{0}, working_bits_{0}, carry_bits_{32};
	std::atomic<uint32_t> rate_{0};
	std::atomic<bool> settle_{false};
	std::atomic<int> fade_cmd_{0};
	std::atomic<bool> silent_{false};
	double fade_ = 1.0;                      // 0 is silence, 1 full level; the level follows half a cosine between them
	int fade_dir_ = 0;                       // -1 going down, +1 coming up
	double fade_step_ = 0;
	std::vector<Dither> dithers_;            // one for every count of bits from 8 to 24, made ahead: nothing is allocated while playing
};

}  // namespace arietta
