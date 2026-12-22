// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "sound_art.h"

#include <QPainter>

#include <algorithm>
#include <cmath>

namespace {
// Match the trace and halo on the Visuals page.
constexpr QRgb ground = 0xff131316, trace = 0xfff3efe7, halo = 0xffff5a36;
constexpr int columns = 1440, depth = 810;
constexpr double spacing = 0.095;  // seconds between ridges
constexpr int rows = 49;
float unit(float x) { return std::clamp(x, 0.f, 1.f); }
}

SoundArt::SoundArt(QQuickItem* parent) : QQuickPaintedItem(parent) {
	setOpaquePainting(true);
	setSmooth(true);
}

void SoundArt::capture(SoundPictures* sound, int picture) {
	if (!sound) return;
	const auto now = sound->position();
	const bool reset = picture != picture_ || sound->stretch() != stretch_ || now < at_;
	if (!reset && now == at_) return;
	const double dt = reset ? 0 : std::min(now - at_, 0.1);
	if (reset) {
		if (picture != NeonHarbour) skyline_ = {};
		ridges_.clear();
		phase_ = 0;
		setTextureSize(picture == Landscape ? QSize(columns, depth) : QSize(lightWidth, lightHeight));
	}
	picture_ = picture;
	stretch_ = sound->stretch();
	at_ = now;
	if (stretch_ && picture == Landscape) {
		const auto curve = sound->curve();
		if (curve.size() != SoundPictures::kBands) return;
		Ridge next{now, {}};
		for (int i = 0; i < SoundPictures::kBands; ++i) {
			const auto v = unit(float((500 - curve[i].y()) / 440));
			next.heights[i] = v * v;
		}
		// Interpolate between actual observations, never backfill a new song.
		if (!ridges_.empty()) {
			const Ridge last = ridges_.back();
			ridges_.pop_back();
			if (now - last.time > rows * spacing) ridges_.clear();
			else for (double t = std::ceil(last.time / spacing - 1e-8) * spacing; t < now - 1e-9; t += spacing) {
				Ridge row{t, {}};
				const double f = (t - last.time) / (now - last.time);
				for (size_t i = 0; i < row.heights.size(); ++i)
					row.heights[i] = float(last.heights[i] + f * (next.heights[i] - last.heights[i]));
				ridges_.push_back(row);
			}
		}
		ridges_.push_back(next);
		while (now - ridges_.front().time > rows * spacing) ridges_.pop_front();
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
		balance_ += follow * (float((levels[3] + levels[4] - levels[0] - levels[1]) * 0.5) - balance_);
		kick_ += follow * (float(sound->beat()) - kick_);

		// Let standing notes keep the waves travelling. The RMS gate takes
		// them to rest in silence and the tap freezes the frame on pause.
		const auto meters = sound->meters();
		const float gate = meters.size() >= 4 ? unit(float(std::max(meters[2], meters[3]) + 78) / 24) : 0;
		phase_ += dt * gate * (1.85 + 1.4 * bass_ + 1.2 * middle_ + 0.65 * treble_ + 2.4 * kick_);

		// Smooth each channel's spectrum in audio time.
		const auto ls = sound->leftCurve(), rs = sound->rightCurve();
		const double smoothing = picture == NeonHarbour ? 0.032 : 0.095;
		const float response = reset ? 1.f : float(1 - std::exp(-dt / smoothing));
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
	else if (picture_ == NeonHarbour) harbour();
	else drawLight();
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
	for (auto it = ridges_.rbegin(); it != ridges_.rend(); ++it) {
		const double age = (at_ - it->time) / (rows * spacing);
		const double perspective = 1 / (1 + 1.5 * age);
		const double front = (perspective - 0.4) / 0.6;
		const double base = depth * (0.36 + 0.54 * front);
		const double span = columns * (0.54 + 0.4 * front);
		const double start = (columns - span) / 2;
		const double step = span / (SoundPictures::kBands - 1);
		// The live line stays white. Earlier ridges start red and fade with distance.
		const bool live = it == ridges_.rbegin();
		const QRgb ink = live ? trace : halo;
		const float strength = live ? 1.f : float(0.13 + 0.87 * front);
		const float red = strength * (qRed(ink) - qRed(ground));
		const float green = strength * (qGreen(ink) - qGreen(ground));
		const float blue = strength * (qBlue(ink) - qBlue(ground));
		float y = float(base);
		for (int i = 1; i < SoundPictures::kBands; ++i) {
			const double u = double(i) / (SoundPictures::kBands - 1);
			const double taper = std::min({1., u * 15, (1 - u) * 15});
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
