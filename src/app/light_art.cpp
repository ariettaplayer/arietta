// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "sound_art.h"

#include <QPainter>

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

namespace {
constexpr float tau = 6.28318530718f;
constexpr int width = 1280, height = 720;
float unit(float x) { return std::clamp(x, 0.f, 1.f); }
float sq(float x) { return x * x; }
float fraction(float x) { return x - std::floor(x); }

// Stable offsets for individual particles. No new noise between frames.
float offset(int i) {
	unsigned v = unsigned(i) * 2654435761u;
	v ^= v >> 16;
	v *= 2246822519u;
	return float(v >> 8) / 16777216;
}

// Only compress excursions near the border. Very loud, wide recordings
// can otherwise cut off the crest of a loop.
float fit(float v, float limit) {
	const float extra = std::abs(v) - limit;
	return extra <= 0 ? v : std::copysign(limit + extra / (1 + extra / 83), v);
}

struct Point { float x, y; };
struct Ink {
	float r, g, b;
	Ink operator*(float f) const { return {r * f, g * f, b * f}; }
	Ink operator+(Ink c) const { return {r + c.r, g + c.g, b + c.b}; }
};

Ink mix(Ink a, Ink b, float f) { return a * (1 - f) + b * f; }

// Accumulate the light along a filament. The faint area around it uses
// a much smaller image. Only the fine lines need the full resolution.
struct Light {
	QRgb* pixels;
	static constexpr int w = width / 8, h = height / 8;
	// 173 kB: kept on the heap, once per thread that draws, not on the stack each frame.
	std::vector<Ink>& halo = buffer();

	static std::vector<Ink>& buffer() {
		static thread_local std::vector<Ink> kept;
		kept.assign(size_t(w) * h, Ink{0, 0, 0});
		return kept;
	}

	static void add(QRgb& pixel, Ink c, float f) {
		pixel = qRgb(std::min(255, qRed(pixel) + int(c.r * f + 0.5f)),
		             std::min(255, qGreen(pixel) + int(c.g * f + 0.5f)),
		             std::min(255, qBlue(pixel) + int(c.b * f + 0.5f)));
	}

	void point(Point p, Ink c) {
		if (!(p.x >= 0 && p.x < width - 1 && p.y >= 0 && p.y < height - 1)) return;
		const int x = int(p.x), y = int(p.y);
		const float fx = p.x - x, fy = p.y - y;
		auto* a = pixels + y * width + x;
		add(a[0], c, (1 - fx) * (1 - fy));
		add(a[1], c, fx * (1 - fy));
		add(a[width], c, (1 - fx) * fy);
		add(a[width + 1], c, fx * fy);
		auto& glow = halo[(y / 8) * w + x / 8];
		glow = glow + c;
	}

	void line(Point a, Point b, Ink c) {
		const float dx = b.x - a.x, dy = b.y - a.y;
		const float length = std::max(std::abs(dx), std::abs(dy));
		const int steps = std::max(1, int(std::ceil(length)));
		c = c * (length / steps);
		for (int k = 0; k < steps; ++k) {
			const float u = float(k) / steps;
			point({a.x + dx * u, a.y + dy * u}, c);
		}
	}

	void spark(Point p, float radius, Ink c) {
		const float scale = 1 / (radius * radius);
		for (int y = std::max(0, int(p.y - radius)); y <= std::min(height - 1, int(p.y + radius)); ++y) {
			const float v = sq(y - p.y) * scale;
			for (int x = std::max(0, int(p.x - radius)); x <= std::min(width - 1, int(p.x + radius)); ++x) {
				const float d = v + sq(x - p.x) * scale;
				if (d < 1) add(pixels[y * width + x], c, sq(1 - d) / (1 + 9 * d));
			}
		}
	}

	void glow(QImage& image) {
		QImage fog(w, h, QImage::Format_RGB32);
		fog.fill(Qt::black);
		for (int j = 1; j < h - 1; ++j) {
			auto* row = reinterpret_cast<QRgb*>(fog.scanLine(j));
			for (int i = 1; i < w - 1; ++i) {
				const int k = j * w + i;
				const auto horizontal = [&](int n) { return halo[n - 1] + halo[n] * 2 + halo[n + 1]; };
				const auto c = (horizontal(k - w) + horizontal(k) * 2 + horizontal(k + w)) * (0.48f / (16 * 64));
				const auto limit = [](float t) { return int(90 * t / (90 + t)); };
				row[i] = qRgb(limit(c.r), limit(c.g), limit(c.b));
			}
		}
		QPainter painter(&image);
		painter.setRenderHint(QPainter::SmoothPixmapTransform);
		painter.setCompositionMode(QPainter::CompositionMode_Plus);
		painter.drawImage(image.rect(), fog);
	}
};

using Signal = std::array<float, SoundPictures::kBands>;
float sample(const Signal& s, float u) {
	const float p = unit(u) * (s.size() - 1);
	const int i = std::min(int(p), int(s.size()) - 2);
	return s[i] + (s[i + 1] - s[i]) * (p - i);
}

struct Music {
	const Signal& spectrumL;
	const Signal& spectrumR;
	float time, bass, treble, kick, balance;
};

// A family of arcs through both poles. A high arc bends back behind
// each pole. Light travels in opposite directions above and below them.
void field(Light& light, const Music& m) {
	const float t = m.time;
	const float gap = 235 + 55 * m.bass + 75 * m.kick;
	const float slant = 32 * std::sin(t * 0.61f) + 65 * m.balance;
	for (int sign : {-1, 1}) {
		for (int j = 0; j < 66; ++j) {
			const float v = (j + 0.25f) / 66;
			const float seed = offset(j + 53);
			const float level = sample(sign < 0 ? m.spectrumL : m.spectrumR, v);
			const float arch = 15 + v * (215 + 50 * m.bass) + 43 * level;
			const float bend = 0.17f + 0.85f * sq(v);
			Point prev{};
			for (int i = 0; i <= 176; ++i) {
				const float u = i / 176.f;
				const float w = std::sin(u * tau / 2);
				const float sweep = 2 * u - 1;
				const float x = gap * (sweep - bend * std::sin(tau * u));
				const float ripple = std::sin(9 * u + 6 * v + sign * t) + 0.5f * std::sin(15 * u - t * 1.34f + 11 * v);
				const float y = slant * sweep + w * (sign * arch + (12 + 19 * m.treble) * ripple + 10 * (seed - 0.5f));
				const Point p{640 + fit(x, 534), 360 + fit(y, 252)};
				const Ink colour = mix({255, 90, 43}, {45, 237, 204}, unit(0.5f + x / (1.5f * gap)));
				constexpr float step = 3.2f / 176;
				const float pulse = fraction(i * step + seed + sign * t * (0.32f + 0.21f * v));
				if (i) light.line(prev, p, colour * (0.126f + 0.22f * level + 0.69f * sq(unit(1 - pulse * 3.7f))));
				if (i && pulse < step) {
					// Locate each moving head between samples, avoiding a twinkle
					// as it crosses from one segment of the arc to the next.
					const float f = pulse / step;
					const Point head{p.x + f * (prev.x - p.x), p.y + f * (prev.y - p.y)};
					light.spark(head, 3.4f, colour * (1.45f + level));
				}
				prev = p;
			}
		}
	}
	for (int sign : {-1, 1}) {
		const Point pole{640 + sign * gap, 360 + sign * slant};
		const Ink colour = sign < 0 ? Ink{255, 78, 35} : Ink{20, 230, 215};
		light.spark(pole, 125, colour * (0.65f + m.kick));
		light.spark(pole, 24, {340, 300, 235});
	}
}

}  // namespace

void SoundArt::drawLight() {
	static_assert(lightWidth == ::width && lightHeight == ::height);
	if (image_.width() != lightWidth) image_ = QImage(lightWidth, lightHeight, QImage::Format_RGB32);
	image_.fill(0xff131316);
	Light light{reinterpret_cast<QRgb*>(image_.bits())};
	const Music music{leftSpectrum_, rightSpectrum_, float(phase_), bass_, treble_, kick_, balance_};
	field(light, music);
	light.glow(image_);
}
