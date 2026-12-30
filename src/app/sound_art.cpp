// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "sound_art.h"

#include <QPainter>

#include <algorithm>
#include <cmath>

namespace {
// (The landscape in the colours it has on the graphics card, land.vert.)
constexpr QRgb ground = 0xff131316, trace = 0xffffecc4, halo = 0xffff8a3c;
constexpr int columns = 1440, depth = 810;
float unit(float x) { return std::clamp(x, 0.f, 1.f); }
// 1 as it comes, 0 before it is gone.
QRgb aged(float n) {
	constexpr int of[][3] = {{120, 62, 170}, {190, 62, 150}, {240, 84, 96}, {255, 120, 60}, {255, 176, 78}};
	const float x = unit(n) * 3.999f, t = x - float(int(x));
	const auto &a = of[int(x)], &b = of[int(x) + 1];
	return qRgb(int(float(a[0]) + t * float(b[0] - a[0])), int(float(a[1]) + t * float(b[1] - a[1])), int(float(a[2]) + t * float(b[2] - a[2])));
}
}

SoundArt::SoundArt(QQuickItem* parent) : QQuickPaintedItem(parent) {
	setOpaquePainting(true);
	setSmooth(true);
}

void SoundArt::capture(SoundPictures* sound, int picture) {
	if (!sound) return;
	const auto now = sound->position();
	const bool reset = picture != picture_ || sound->stretch() != stretch_ || now < at_ || sound->top() != top_;
	if (!reset && now == at_) return;
	const double dt = reset ? 0 : std::min(now - at_, 0.1);
	if (reset) {
		if (picture == Landscape) skyline_ = {};
		ridges_.clear();
		phase_ = 0;
		setTextureSize(picture == Landscape ? QSize(columns, depth) : QSize(lightWidth, lightHeight));
	}
	picture_ = picture;
	top_ = sound->top();
	stretch_ = sound->stretch();
	at_ = now;
	if (stretch_ && picture == Landscape) {
		ridges_.add(*sound);
	} else if (stretch_) {
		// The lamp levels are already smoothed and span over 60 dB. Bring out
		// changes relative to the passage, even on a fairly constant master.
		const auto levels = sound->lights();
		const float follow = reset ? 1.f : float(1 - std::exp(-dt / 0.065));
		const float slow = reset ? 1.f : float(1 - std::exp(-dt / 1.15));
		const auto band = [&](int i) {
			const float level = float((levels[i] + levels[i + 3]) * 0.5);
			average_[i] += slow * (level - average_[i]);
			return unit(level + 2.8f * (level - average_[i]));
		};
		bass_ += follow * (band(0) - bass_);
		middle_ += follow * (band(1) - middle_);
		treble_ += follow * (band(2) - treble_);
		kick_ += follow * (float(sound->beat()) - kick_);

		// Let standing notes keep the waves travelling. The RMS gate takes
		// them to rest in silence and the tap freezes the frame on pause.
		const auto meters = sound->meters();
		const float gate = meters.size() >= 4 ? unit(float(std::max(meters[2], meters[3]) + 78) / 24) : 0;
		phase_ += dt * gate * (1.85 + 1.4 * bass_ + 1.2 * middle_ + 0.65 * treble_ + 2.4 * kick_);

		// Smooth each channel's spectrum in audio time.
		const auto ls = sound->leftCurve(), rs = sound->rightCurve();
		const float response = reset ? 1.f : float(1 - std::exp(-dt / 0.032));
		for (int i = 0; i < SoundPictures::kBands; ++i) {
			leftSpectrum_[i] += response * (unit(float((250 - ls.value(i).y()) / 235)) - leftSpectrum_[i]);
			rightSpectrum_[i] += response * (unit(float((rs.value(i).y() - 250) / 235)) - rightSpectrum_[i]);
		}
	}
	update();
}

void SoundArt::paint(QPainter* painter) {
	if (!stretch_) { painter->fillRect(boundingRect(), QColor::fromRgb(ground)); return; }
	if (picture_ == Landscape) landscape();
	else harbour();
	painter->drawImage(boundingRect(), image_);
}

void SoundArt::landscape() {
	if (image_.width() != columns) image_ = QImage(columns, depth, QImage::Format_RGB32);
	image_.fill(ground);
	auto* pixels = reinterpret_cast<QRgb*>(image_.bits());
	// The front ridge stays at the same depth. Reuse its vertical gradient.
	static const auto wash = [] {
		std::array<QRgb, depth> colours;
		for (int j = 0; j < depth; ++j) {
			const float fade = 0.35f * unit((0.9f - float(j) / depth) / 0.59f);
			colours[j] = qRgb(qRed(ground) + int(fade * (qRed(halo) - qRed(ground))),
			                  qGreen(ground) + int(fade * (qGreen(halo) - qGreen(ground))),
			                  qBlue(ground) + int(fade * (qBlue(halo) - qBlue(ground))));
		}
		return colours;
	}();
	// Draw from front to back. Each column remembers its skyline so that
	// foreground peaks hide more distant lines without repainting the valleys.
	std::array<float, columns> horizon;
	horizon.fill(depth);
	const auto& ridges = ridges_.all();
	for (auto it = ridges.rbegin(); it != ridges.rend(); ++it) {
		const double age = (at_ - it->time) / ridges_.seconds();
		const double perspective = 1 / (1 + 1.5 * age);
		const double front = (perspective - 0.4) / 0.6;
		const double base = depth * (0.36 + 0.54 * front);
		const double span = columns * (0.54 + 0.4 * front);
		const double start = (columns - span) / 2;
		const double step = span / (SoundPictures::kBands - 1);
		// The live line is the brightest. Earlier ridges go from gold through rose to violet, and fade with distance.
		const bool live = it == ridges.rbegin();
		const QRgb ink = live ? trace : aged(float(front));
		const float strength = live ? 1.f : float(0.13 + 0.87 * front);
		const float red = strength * (qRed(ink) - qRed(ground));
		const float green = strength * (qGreen(ink) - qGreen(ground));
		const float blue = strength * (qBlue(ink) - qBlue(ground));
		float y = float(base);
		for (int i = 1; i < SoundPictures::kBands; ++i) {
			const double u = double(i) / (SoundPictures::kBands - 1);
			const double taper = std::min({1., u * 40, (1 - u) * 40});      // (three bands at either end)
			const float end = float(base - depth * 0.59 * perspective * taper * it->heights[i]);
			const float slope = float((end - y) / step);
			const float radius = (live ? 1.35f : float(0.55 + 0.33 * front)) * std::sqrt(1 + slope * slope);
			const double x0 = start + step * (i - 1);
			const int stop = int(std::ceil(start + step * i));
			for (int x = int(std::ceil(x0)); x < stop; ++x) {
				const float centre = y + slope * float(x - x0);
				const float top = centre - radius;
				if (top >= horizon[x]) continue;
				const int bottom = std::min(depth, int(std::ceil(std::min(centre + radius, horizon[x]))));
				for (int j = std::max(0, int(top)); j < bottom; ++j) {
					const float cover = unit(std::min({j + 1.f, centre + radius, horizon[x]}) - std::max(float(j), top));
					auto& pixel = pixels[j * columns + x];
					pixel = qRgb(qRed(pixel) + int(cover * red), qGreen(pixel) + int(cover * green),
					             qBlue(pixel) + int(cover * blue));
				}
				if (live)
					for (int j = bottom; j < base; ++j) pixels[j * columns + x] = wash[j];
				horizon[x] = top;
			}
			y = end;
		}
	}
}
