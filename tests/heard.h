// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// For the tests of the pictures (test_pictures.cpp, test_light.cpp): a sound heard frame by frame, and a graphics card that
// draws nothing.
#include <gtest/gtest.h>
#include <rhi/qrhi.h>

#include <array>
#include <cmath>
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

#include "app/card_made.h"
#include "app/sound_pictures.h"
#include "engine/tap.h"

namespace {
constexpr int kRate = 48000;
using Sound = std::function<std::array<double, 2>(double)>;      // both channels at a moment, in seconds

// The sound, heard frame by frame.
struct Heard {
	std::shared_ptr<arietta::Tap> tap = std::make_shared<arietta::Tap>();
	SoundPictures sound{tap};
	double heard = 0.5, now = 0;               // (the place, and the time it is: the same film however busy this computer is)
	arietta::AudioFormat format;
	std::vector<float> pcm;

	Heard(const Sound& of, double seconds) {
		sound.setClock([this] { return now; });
		sound.look(true);
		format.rate = kRate;
		format.channels = 2;
		format.bits = 32;
		format.pcm = arietta::PcmFormat::F32;
		pcm.resize((size_t)(seconds * kRate) * 2);
		for (size_t i = 0; i < pcm.size() / 2; ++i) {
			const auto v = of((double)i / kRate);
			pcm[2 * i] = (float)v[0], pcm[2 * i + 1] = (float)v[1];
		}
		begin();
	}
	~Heard() { tap->end(&sound); }
	void begin() {
		tap->begin(&sound, format, [this] { return heard; });
		tap->put(&sound, reinterpret_cast<const uint8_t*>(pcm.data()), pcm.size() * sizeof(float), 0);
	}
	void to(double second, const std::function<void()>& frame = {}) {
		while (heard < second - 1e-6) {
			heard += 1. / 60, now += 1. / 60;
			sound.step(1. / 60);
			if (frame) frame();
		}
	}
};

// (By the sample, so that it is the same whatever was asked for before.)
[[maybe_unused]] double noise(double t) {
	uint64_t x = (uint64_t)std::llround(t * kRate) * 0x9E3779B97F4A7C15u;
	x = (x ^ x >> 30) * 0xBF58476D1CE4E5B9u, x = (x ^ x >> 27) * 0x94D049BB133111EBu;
	return (double)(x >> 32) / 2147483648.0 - 1;
}
[[maybe_unused]] double chord(double t) {
	double sum = 0;
	for (const double hz : {110., 220., 330., 550., 880., 1320., 2200., 3520., 5000.}) sum += 0.09 * std::sin(2 * M_PI * hz * t + hz);
	return sum;
}
[[maybe_unused]] Sound gated(double hz, const std::function<double(double)>& of) {
	return [=](double t) -> std::array<double, 2> { const double v = std::fmod(t * hz, 1) < 0.5 ? of(t) : 0; return {v, v}; };
}

// A graphics card that draws nothing, but has everything asked of it, and a frame of it.
struct Card {
	std::unique_ptr<QRhi> rhi;
	std::unique_ptr<QRhiTexture> texture;
	std::unique_ptr<QRhiTextureRenderTarget> target;
	std::unique_ptr<QRhiRenderPassDescriptor> pass;
	Card() {
		QRhiNullInitParams nothing;
		rhi.reset(QRhi::create(QRhi::Null, &nothing));
		size(QSize(640, 360));
	}
	void size(QSize s) {
		target.reset(), pass.reset();
		texture.reset(rhi->newTexture(QRhiTexture::RGBA8, s, 1, QRhiTexture::RenderTarget));
		texture->create();
		target.reset(rhi->newTextureRenderTarget({QRhiColorAttachment(texture.get())}));
		pass.reset(target->newCompatibleRenderPassDescriptor());
		target->setRenderPassDescriptor(pass.get());
		target->create();
	}
	void frame(const std::function<void(QRhiCommandBuffer*)>& draw) {
		QRhiCommandBuffer* cb = nullptr;
		ASSERT_EQ(rhi->beginOffscreenFrame(&cb), QRhi::FrameOpSuccess);
		draw(cb);
		rhi->endOffscreenFrame();
	}
};
// Whatever is made on the card, each in its turn cannot be: then there is no picture and that is said, nothing is
// drawn with what is not there, and at the next beginning there is one again.
template <typename Scene> void fails_and_comes_back(const std::function<void(Scene&, Card&)>& init, const std::function<void(Scene&, Card&, QRhiCommandBuffer*)>& draw) {
	Card card;
	auto scene = std::make_unique<Scene>();
	const auto twice = [&] {
		init(*scene, card);
		for (const QSize s : {QSize(640, 360), QSize(1280, 720)}) {
			card.size(s);
			card.frame([&](QRhiCommandBuffer* cb) { draw(*scene, card, cb); });
		}
	};
	twice();
	ASSERT_TRUE(scene->works());
	int failed = 0;
	for (int at = 1; at < 1000; ++at) {
		scene = std::make_unique<Scene>();
		card::fails_at = at;
		twice();
		const bool reached = card::fails_at == 0;
		card::fails_at = 0;
		if (!reached) break;
		++failed;
		EXPECT_FALSE(scene->works()) << "without the " << at << "th";
		EXPECT_TRUE(scene->ever()) << "there may be room another time";
		card.size(QSize(320, 180));
		if (at % 20 == 0) twice();                  // (pictures are read for each)
		else init(*scene, card);
		EXPECT_TRUE(scene->works()) << "after the " << at << "th failed";
	}
	EXPECT_GT(failed, 40);
}
}  // namespace
