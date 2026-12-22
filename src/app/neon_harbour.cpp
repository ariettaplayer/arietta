// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "sound_art.h"

#include <QPainter>
#include <QPainterPath>

#include <algorithm>
#include <cmath>

namespace {
constexpr int wide = 1280, tall = 720, quay = 484;
const QColor cyan(42, 226, 255), rose(255, 54, 132), amber(255, 147, 63);

// Reproducible detail. The geometry and the weather pattern are the same
// every time this view opens, regardless of the machine's frame rate.
double noise(int i) {
	unsigned v = unsigned(i) * 2654435761u;
	v ^= v >> 16;
	v *= 2246822519u;
	return double(v >> 8) / 16777216;
}

QColor tint(QColor ink, double opacity) {
	ink.setAlphaF(std::clamp(opacity, 0., 1.));
	return ink;
}

void haze(QPainter& p, double x, double y, double rx, double ry, QColor ink, double amount) {
	p.save();
	p.translate(x, y);
	p.scale(rx, ry);
	QRadialGradient g(0, 0, 1);
	g.setColorAt(0, tint(ink, amount));
	g.setColorAt(0.33, tint(ink, 0.43 * amount));
	g.setColorAt(1, tint(ink, 0));
	p.fillRect(QRectF(-1, -1, 2, 2), g);
	p.restore();
}

void tube(QPainter& p, QLineF line, QColor ink, double width, double strength) {
	for (double spread : {6., 2.5, 1.}) {
		p.setPen(QPen(tint(ink, strength / (spread * spread)), width * spread, Qt::SolidLine, Qt::RoundCap));
		p.drawLine(line);
	}
	p.setPen(QPen(tint(Qt::white, 0.7 * strength), width * 0.34));
	p.drawLine(line);
}

void sky(QPainter& p) {
	QLinearGradient air(0, 0, 0, quay);
	air.setColorAt(0, QColor(7, 9, 29));
	air.setColorAt(0.35, QColor(45, 37, 83));
	air.setColorAt(0.72, QColor(184, 67, 109));
	air.setColorAt(1, QColor(255, 133, 87));
	p.fillRect(0, 0, wide, quay, air);
	haze(p, 240, 304, 575, 490, QColor(21, 166, 205), 0.95);
	haze(p, 810, 250, 520, 410, QColor(255, 73, 71), 0.89);
	for (int i = 0; i < 390; ++i) {
		const double x = wide * noise(i + 13), y = 230 * noise(i + 801);
		p.fillRect(QRectF(x, y, 1.3, 1.2), tint(Qt::white, noise(i + 894) * 0.6));
	}
	haze(p, 788, 214, 240, 240, QColor(255, 147, 49), 0.72);
	QLinearGradient sun(0, 103, 0, 325);
	sun.setColorAt(0, QColor(255, 228, 163));
	sun.setColorAt(0.55, QColor(255, 152, 74));
	sun.setColorAt(1, QColor(253, 76, 80));
	p.setPen(Qt::NoPen);
	p.setBrush(sun);
	p.drawEllipse(QPointF(788, 214), 111, 111);
	// Long wisps cross the disc and pick up the haze above the roofs.
	for (int i = 1; i < 124; ++i) {
		const double y = 40 + 330 * noise(3801 + i);
		haze(p, wide * noise(i), y, 50 + 380 * noise(i + 234), 1 + 16 * noise(i + 861),
		     y > 205 ? QColor(204, 76, 102) : QColor(35, 29, 71), 0.06 + 0.35 * noise(611 + i));
	}
}

void skyline(QPainter& p, int layer, QColor wall) {
	// Narrow, distant towers give way to larger foreground blocks.
	const int step = 3 + layer * 2;
	for (int x = -24; x < wide; ) {
		const int seed = x * 71 + layer * 991;
		const int w = int((11 + layer * 10) * (0.5 + noise(seed)));
		const double bank = std::abs(x - 640.) / 640;
		const int y = int(257 + layer * 47 + 118 * noise(seed + 12) - bank * bank * (90 + layer * 39));
		p.fillRect(x, y, w + 1, quay - y, wall);
		p.fillRect(x + w / 6, y - 6, w / 2, 10, wall);
		const int pole = int(64 * noise(seed + 17));
		p.fillRect(x + w / 3, y - pole, 1, pole, wall);
		if (pole > 39) p.fillRect(x + w / 3, y - pole, 2, 2, QColor(255, 95, 92));
		p.fillRect(x, y, w / 5, quay - y, QColor(7, 10, 28, 62));
		const QColor ink = x < 640 ? cyan : rose;
		for (int j = y + step; j < quay; j += step) {
			if (noise(j + seed) < 0.32) continue;
			for (int i = x + 2; i < x + w - 2; i += step) {
				const double f = noise(i + j * 27);
				if (f > 0.57) p.fillRect(i, j, step - 2, 1 + layer / 2,
				                        tint(f > 0.92 ? amber : ink, (f - 0.46) * (0.3 + layer * 0.41)));
			}
		}
		if (layer > 0 && noise(seed + 47) > 0.62)
			tube(p, QLineF(x + w - 3, y + 4, x + w - 3, y + w * 1.6), ink, 1.6, 0.68);
		x += w;
	}
}

// A stepped facade, service decks and aerials silhouetted against the sky.
void tower(QPainter& p, int x, int y, int w, QColor ink, int sign) {
	const QColor dark(8, 10, 27);
	p.fillRect(x, y, w, quay - y, dark);
	p.fillRect(x + 6, y - 18, w - 19, 20, dark);
	p.fillRect(x + w / 3, y - 31, w / 3, 19, dark);
	for (int i = 0; i < 7; ++i) {
		const int h = 16 + int(noise(x + i) * 73);
		const int a = x + w / 2 + 5 * i - 16;
		p.fillRect(a, y - h - 16, 2, h, dark);
		if (h > 55) {
			p.fillRect(a, y - h - 17, 2, 3, rose);
			haze(p, a + 1, y - h - 16, 8, 8, rose, 0.72);
		}
	}
	const int edge = sign < 0 ? x : x + w;
	for (int j = y + 6; j < quay; j += 9) {
		for (int i = 4; i < w - 5; i += 7) {
			const double f = noise(x + i * 7 + j * 149);
			if (f > 0.38) p.fillRect(x + i, j, 4, 3, tint(f > 0.94 ? amber : ink, 0.03 + 0.45 * f * f));
		}
		if ((j - y - 6) % 54 == 0) {
			p.fillRect(x - 5, j - 2, w + 10, 6, dark);
			p.fillRect(x - 5, j - 2, w + 10, 1, tint(ink, 0.32));
		}
	}
	p.fillRect(std::min(edge, edge - sign * w / 3), y, w / 3, quay - y, tint(ink, 0.08));
	tube(p, QLineF(edge, y, edge, y + (quay - y) * 0.62), ink, 2, 0.92);
	tube(p, QLineF(x + 6, y - 16, x + w - 13, y - 16), ink, 2, 0.86);
}

QImage city() {
	QImage image(wide, quay, QImage::Format_RGB32);
	QPainter p(&image);
	p.setRenderHint(QPainter::Antialiasing);
	sky(p);
	skyline(p, 0, QColor(86, 54, 93));
	haze(p, 750, 375, 700, 160, QColor(255, 113, 99), 0.84);
	skyline(p, 1, QColor(36, 34, 73));
	tower(p, 401, 186, 47, cyan, 1);
	tower(p, 896, 196, 53, rose, -1);
	haze(p, 403, 351, 411, 240, QColor(57, 169, 214), 0.52);
	haze(p, 888, 341, 400, 215, QColor(255, 75, 135), 0.55);
	skyline(p, 2, QColor(17, 21, 49));
	tower(p, 236, 116, 87, cyan, 1);
	tower(p, 980, 98, 117, rose, -1);
	tower(p, 1092, 258, 88, amber, -1);
	tower(p, 54, 51, 142, cyan, 1);
	tower(p, 1170, 28, 133, rose, -1);
	haze(p, 260, 440, 470, 160, cyan, 0.36);
	haze(p, 990, 455, 420, 160, rose, 0.38);
	// Elevated railways on both sides of the inlet.
	for (int side : {-1, 1}) {
		const QColor ink = side < 0 ? cyan : rose;
		p.save();
		p.translate(side < 0 ? 0 : wide, 0);
		p.scale(-side, 1);
		p.shear(0, 0.19);
		for (int x = 26; x < 424; x += 74) p.fillRect(x, 309, 11, 176, QColor(9, 11, 29));
		p.fillRect(414, 294, 28, 114, QColor(10, 13, 30));
		p.fillRect(418, 288, 17, 7, QColor(10, 13, 30));
		p.fillRect(0, 303, 436, 15, QColor(8, 10, 26));
		tube(p, QLineF(0, 307, 436, 307), ink, 2, 0.84);
		for (int i = 0; i < 40; ++i) p.fillRect(i * 11, 299, 2, 4, QColor(5, 8, 21));
		p.restore();
	}
	p.fillRect(0, quay - 15, wide, 15, QColor(7, 9, 25));
	for (int x = 2; x < wide; x += 9)
		p.fillRect(x, quay - 7, 5, 2, tint(x < 640 ? cyan : rose, 0.33 + 0.65 * noise(x)));
	return image;
}

// The shoreline is a pair of spectra. Bass meets in the centre of the
// harbour. High frequencies run up the banks towards the two signs.
using Spectrum = std::array<float, SoundPictures::kBands>;
void waterfront(QPainter& p, int side, const Spectrum& bands, float beat) {
	const QColor ink = side < 0 ? cyan : rose;
	for (int i = 0; i < 60; ++i) {
		const double level = std::max(bands[2 * i], bands[2 * i + 1]);
		const int x = 640 + side * (i * 10 + 5);
		const double h = 6 + 188 * level * (0.48 + 0.52 * level) * (0.82 + 0.18 * noise(i + 681));
		const int y = quay - 15 - int(h);
		p.fillRect(x - 5, y, 10, quay - y - 15, QColor(7, 9, 25, 225));
		if (level < 0.05) continue;
		p.fillRect(x - 3, y, 6, int(h), tint(ink, 0.09 + level * 0.38));
		for (int j = quay - 20; j > y; j -= 5)
			p.fillRect(x - 3, j, 6, 2, tint(ink, level * (0.68 + 0.54 * noise(j / 5 + i * 319))));
		haze(p, x, y, 18, 30, ink, level * 0.84);
		p.fillRect(x - 4, y, 8, 2, tint(Qt::white, level));
	}
	// A bass hit sends two headlights down the rails towards the harbour.
	if (beat > 0.02) {
		const double at = 406 * (1 - std::sqrt(beat));
		const double x = side < 0 ? at : wide - at;
		const double y = 307 + 0.19 * at;
		haze(p, x, y, 47, 21, ink, beat);
		tube(p, QLineF(x + side * 35, y - 6.65, x, y), ink, 3.2, std::sqrt(beat));
	}
	// The towers' signs are lit in sections from the same channel.
	const int x = side < 0 ? 162 : 1027, y = side < 0 ? 104 : 143;
	p.fillRect(x - 24, y - 11, 48, 161, QColor(10, 7, 25));
	const double energy = *std::max_element(bands.begin(), bands.end());
	tube(p, QLineF(x - 24, y - 11, x - 24, y + 150), ink, 2, 0.35 + 0.65 * energy);
	tube(p, QLineF(x + 24, y - 11, x + 24, y + 150), ink, 2, 0.35 + 0.65 * energy);
	for (int i = 0; i < 3; ++i) {
		const auto first = bands.begin() + (2 - i) * 40;
		const double power = *std::max_element(first, first + 40);
		const int cy = y + i * 49 + 21;
		const double brightness = 0.44 + 0.56 * power;
		haze(p, x, cy, 73, 62, ink, power * 0.75);
		if (i == 0) {
			tube(p, QLineF(x - 14, cy + 14, x - 5, cy - 14), ink, 3, brightness);
			tube(p, QLineF(x - 5, cy - 14, x + 5, cy - 14), ink, 3, brightness);
			tube(p, QLineF(x + 5, cy - 14, x + 14, cy + 14), ink, 3, brightness);
		} else if (i == 1) {
			for (int j : {-1, 0, 1}) tube(p, QLineF(x - 12, cy + 10 * j, x + 12, cy + 10 * j), ink, 3, brightness);
		} else {
			for (int j : {-1, 1}) tube(p, QLineF(x + j * 13, cy - 13, x, cy + 13), ink, 3, brightness);
		}
	}
	haze(p, x, y + 74, 80 + 60 * beat, 170, ink, 0.12 + beat * 0.24);
}

// Sample the lit waterfront across the water. Displace short runs together
// so ripples catch the lights as broken horizontal streaks, longer nearby.
void water(QImage& frame, double phase, float bass) {
	auto* pixels = reinterpret_cast<QRgb*>(frame.bits());
	for (int y = quay; y < tall; ++y) {
		const double u = double(y - quay) / (tall - quay);
		const double drift = phase * (0.8 + noise(y * 3)) + 6.28 * noise(y + 8);
		const double swell = std::sin(drift);
		const double shimmer = 0.24 + 0.44 * noise(612 + y) + 0.09 * swell;
		const int spread = int(3 + 19 * u);
		const int displacement = int(2 + u * (49 + 34 * bass));
		auto* row = pixels + y * wide;
		for (int x = 0; x < wide; x += spread) {
			const double ripple = 2 * noise(x + y * 7369) - 1;
			const int sx = std::clamp(x + int((0.55 * ripple + 0.45 * swell) * displacement), 0, wide - 2);
			const int sy = std::clamp(quay - 1 - int(u * (224 + 77 * ripple + 48 * swell)), 0, quay - 1);
			const QRgb a = pixels[sy * wide + sx], b = pixels[sy * wide + sx + 1];
			const double light = shimmer * (0.59 - u * 0.25);
			const QRgb reflection = qRgb(3 + int((qRed(a) + qRed(b)) * light),
			                             4 + int((qGreen(a) + qGreen(b)) * light),
			                             15 + int((qBlue(a) + qBlue(b)) * light));
			std::fill(row + x, row + std::min(wide, x + spread), reflection);
		}
	}
}

void rain(QPainter& p, double phase, float treble) {
	p.setPen(QPen(tint(QColor(160, 207, 255), 0.12 + treble * 0.17), 0.8));
	for (int i = 1; i < 390; ++i) {
		const double speed = 0.32 + 0.54 * noise(i + 77);
		const double y = std::fmod(noise(i) + phase * speed * 0.12, 1.) * (tall + 30);
		const double x = std::fmod(noise(3200 + i) * wide + 116 - y * 0.13, double(wide));
		p.drawLine(QLineF(x, y, x + speed * 2.4, y - speed * 18));
	}
}

void pier(QPainter& p) {
	const QColor dark(4, 6, 16);
	// A loading crane on the opposite pier.
	p.fillRect(1082, 535, 198, 12, dark);
	for (int x = 1090; x < wide; x += 38) p.fillRect(x, 547, 6, 53, dark);
	p.setPen(QPen(dark, 8));
	p.drawLine(1130, 535, 1184, 385);
	p.drawLine(1231, 535, 1184, 385);
	p.drawLine(1022, 433, 1253, 433);
	p.setPen(QPen(dark, 1.8));
	p.drawLine(1023, 433, 1184, 384);
	p.drawLine(1084, 433, 1184, 384);
	p.drawLine(1252, 433, 1184, 384);
	p.drawLine(1057, 433, 1057, 493);
	p.fillRect(1053, 490, 8, 8, dark);
	p.fillRect(1161, 416, 40, 35, dark);
	p.fillRect(1220, 433, 32, 19, dark);
	p.fillRect(1165, 421, 14, 6, amber);
	for (int x : {1024, 1251}) tube(p, QLineF(x, 429, x, 432), rose, 2, 0.9);
	p.fillRect(0, 639, 311, 24, dark);
	p.fillRect(0, 663, 128, 57, dark);
	for (int i : {153, 172, 262, 281}) p.fillRect(i, 658, 8, 62, dark);
	for (int i = 0; i < 300; i += 32) p.fillRect(i, 613, 3, 26, dark);
	p.fillRect(0, 613, 291, 3, dark);
	p.fillRect(0, 624, 291, 2, dark);
	p.fillRect(48, 401, 13, 238, dark);
	p.fillRect(44, 394, 61, 8, dark);
	tube(p, QLineF(76, 403, 103, 403), amber, 3, 1);
	haze(p, 90, 411, 59, 49, amber, 0.66);
	p.setPen(QPen(dark, 3));
	p.setBrush(Qt::NoBrush);
	for (int i : {0, 1}) {
		QPainterPath cable;
		cable.moveTo(-2, 354 + 15 * i);
		cable.quadTo(30, 406 + i * 12, 54, 405 + 19 * i);
		p.drawPath(cable);
	}
}
}  // namespace

void SoundArt::harbour() {
	static_assert(wide == lightWidth && tall == lightHeight);
	if (skyline_.isNull()) skyline_ = city();
	if (image_.size() != QSize(wide, tall)) image_ = QImage(wide, tall, QImage::Format_RGB32);
	{
		QPainter p(&image_);
		p.drawImage(0, 0, skyline_);
		p.setRenderHint(QPainter::Antialiasing);
		waterfront(p, -1, leftSpectrum_, kick_);
		waterfront(p, 1, rightSpectrum_, kick_);
	}
	water(image_, phase_, bass_);
	QPainter p(&image_);
	p.setRenderHint(QPainter::Antialiasing);
	pier(p);
	rain(p, phase_, treble_);
}
