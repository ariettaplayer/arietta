// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "vectorscope.h"

#include <QPainter>

#include <algorithm>
#include <array>
#include <cmath>

namespace {
// Dim mint at the edges, a white core where the beam crosses itself.
const auto phosphor = [] {
	QList<QRgb> colours;
	for (int i = 0; i < 256; ++i) {
		const double t = i / 255.;
		colours.append(qRgba(50 + qRound(205 * t), 244 + qRound(11 * t), 197 + qRound(58 * t),
		                     qRound(255 * (1 - std::pow(1 - t, 3)))));
	}
	return colours;
}();
}

Vectorscope::Vectorscope(QQuickItem* parent) : QQuickPaintedItem(parent) {
	setTextureSize(QSize(kSide, kSide));
	setSmooth(true);
}

void Vectorscope::setSound(SoundPictures* sound) {
	if (sound_ == sound) return;
	if (sound_) disconnect(sound_, &SoundPictures::changed, this, &Vectorscope::capture);
	sound_ = sound;
	stretch_ = 0;
	if (sound_) {
		connect(sound_, &SoundPictures::changed, this, &Vectorscope::capture);
		capture();
	} else {
		light_ = {};
		halo_ = {};
		seen_[0] = seen_[1] = {};
		update();
	}
	emit soundChanged();
}

void Vectorscope::capture() {
	const double now = sound_->position();
	const bool reset = stretch_ != sound_->stretch() || now < at_ || now - at_ > 0.5;
	const double elapsed = reset ? 1. / 30 : now - at_;
	if (light_.isNull()) {
		light_ = QImage(kSide, kSide, QImage::Format_Indexed8);
		light_.setColorTable(phosphor);
		light_.fill(0);
	}
	if (reset) {
		light_.fill(0);
	} else if (elapsed <= 0) {
		return;
	} else {
		// Calm, the light stays so long that a sound going on and off several times a second does not take the whole
		// glass with it: within WCAG 2.2's limit for flashing at every such rate (tests/flash_check.h).
		const double decay = std::exp(-elapsed / (calm_ ? 0.8 : 0.07));
		std::array<uchar, 256> fade{};
		for (int i = 0; i < 256; ++i) fade[i] = uchar(i * decay);
		auto* pixels = light_.bits();
		for (qsizetype i = 0, end = light_.sizeInBytes(); i < end; ++i) pixels[i] = fade[pixels[i]];
	}
	at_ = now;
	stretch_ = sound_->stretch();
	const auto points = sound_->vectors(elapsed);
	const double beam = calm_ ? 18 : 72;
	// A sample advances the beam to the next position. Split its light
	// between neighbouring pixels to keep fine diagonals continuous.
	const auto add = [](uchar& v, double amount) { v = uchar(std::min(255, v + qRound(amount))); };
	auto* pixels = light_.bits();
	const auto stride = light_.bytesPerLine();
	QPointF last;
	bool haveLast = false;
	for (const auto& p : points) {
		if (!std::isfinite(p.x()) || !std::isfinite(p.y())) { haveLast = false; continue; }
		const QPointF next = QPointF(kSide / 2, kSide / 2) + p * (kSide / 2 - 3);
		if (haveLast && (!p.isNull() || next != last)) {
			const auto d = next - last;
			const int steps = std::max(1, int(std::ceil(std::max(std::abs(d.x()), std::abs(d.y())))));
			for (int i = 1; i <= steps; ++i) {
				const QPointF q = last + d * (double(i) / steps);
				const int x = int(q.x()), y = int(q.y());
				const double fx = q.x() - x, fy = q.y() - y;
				auto* a = pixels + y * stride + x;
				auto* b = a + stride;
				add(a[0], beam * (1 - fx) * (1 - fy));
				add(a[1], beam * fx * (1 - fy));
				add(b[0], beam * (1 - fx) * fy);
				add(b[1], beam * fx * fy);
			}
		}
		last = next;
		haveLast = true;
	}
	// Spread a little of the beam into the glass. Accumulate in 8 px
	// cells, then let bilinear filtering soften the halo at display size.
	constexpr int cell = 8, side = kSide / cell;
	if (halo_.isNull()) halo_ = QImage(side, side, QImage::Format_ARGB32_Premultiplied);
	for (int y = 0; y < side; ++y) {
		auto* row = reinterpret_cast<QRgb*>(halo_.scanLine(y));
		for (int x = 0; x < side; ++x) {
			int sum = 0;
			for (int j = 0; j < cell; ++j) {
				const auto* line = pixels + (y * cell + j) * stride + x * cell;
				for (int i = 0; i < cell; ++i) sum += line[i];
			}
			const int alpha = std::min(104, (sum + 59) / 60);
			row[x] = qPremultiply(qRgba(44, 245, 180, alpha));
		}
	}
	if (!calm_ || may_be_seen()) seen_[0] = light_, seen_[1] = halo_;
	update();
}

// A computer that has much else to do draws late, and then so much light comes and goes at once that even the calm one would flash.
bool Vectorscope::may_be_seen() {
	// How bright the glass is with the beam's light on the halo's (by eights).
	static const auto lights = [] {
		std::array<std::array<float, 256>, 14> light{};
		for (size_t h = 0; h < light.size(); ++h)
			for (int i = 0; i < 256; ++i) {
				const auto over = [&](int glass, int halo, int beam) {
					const double a = double(h) * 8 / 255, b = qAlpha(phosphor[i]) / 255., v = ((glass * (1 - a) + halo * a) * (1 - b) + beam * b) / 255;
					return v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4);
				};
				light[h][size_t(i)] = float(0.2126 * over(12, 44, qRed(phosphor[i])) + 0.7152 * over(28, 245, qGreen(phosphor[i])) + 0.0722 * over(29, 180, qBlue(phosphor[i])));
			}
		return light;
	}();
	// Four by four pixels of every sixteen by sixteen, not in the same place of each.
	constexpr int part = kSide / kParts;
	for (int y = 0; y < kParts; ++y)
		for (int x = 0; x < kParts; ++x) {
			const int left = x * part + (x + 2 * y) % 4 * 4, top = y * part + (y + 2 * x) % 4 * 4;
			const auto& light = lights[size_t(qAlpha(halo_.pixel(left / 8, top / 8)) / 8)];
			float sum = 0;
			for (int j = 0; j < 4; ++j) {
				const uchar* const line = light_.constScanLine(top + j) + left;
				for (int i = 0; i < 4; ++i) sum += light[line[i]];
			}
			bright_[size_t(y * kParts + x)] = sum / 16;
		}
	const double wide = std::max(1., sound_->screen().width()) / std::max(1., width());
	gate_.field(wide / 3, wide / 4);
	return gate_.lets(sound_->clock(), bright_);
}

void Vectorscope::paint(QPainter* painter) {
	if (seen_[0].isNull()) return;
	// The beam often occupies only a narrow strip. Skip empty glass,
	// leaving a cell on each side for the bilinear filter.
	int left = seen_[1].width(), right = -1, top = seen_[1].height(), bottom = -1;
	for (int y = 0; y < seen_[1].height(); ++y) {
		const auto* row = reinterpret_cast<const QRgb*>(seen_[1].constScanLine(y));
		for (int x = 0; x < seen_[1].width(); ++x) {
			if (!row[x]) continue;
			left = std::min(left, x);
			right = std::max(right, x);
			top = std::min(top, y);
			bottom = y;
		}
	}
	if (right < 0) return;
	const double dx = width() / seen_[1].width(), dy = height() / seen_[1].height();
	painter->save();
	painter->setClipRect(QRectF((left - 1) * dx, (top - 1) * dy,
	                            (right - left + 3) * dx, (bottom - top + 3) * dy), Qt::IntersectClip);
	painter->setRenderHint(QPainter::SmoothPixmapTransform);
	painter->drawImage(boundingRect(), seen_[1]);
	painter->drawImage(boundingRect(), seen_[0]);
	painter->restore();
}
