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
		const double decay = std::exp(-elapsed / 0.07);
		std::array<uchar, 256> fade{};
		for (int i = 0; i < 256; ++i) fade[i] = uchar(i * decay);
		auto* pixels = light_.bits();
		for (qsizetype i = 0, end = light_.sizeInBytes(); i < end; ++i) pixels[i] = fade[pixels[i]];
	}
	at_ = now;
	stretch_ = sound_->stretch();
	const auto points = sound_->vectors(elapsed);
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
				add(a[0], 72 * (1 - fx) * (1 - fy));
				add(a[1], 72 * fx * (1 - fy));
				add(b[0], 72 * (1 - fx) * fy);
				add(b[1], 72 * fx * fy);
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
	update();
}

void Vectorscope::paint(QPainter* painter) {
	if (light_.isNull()) return;
	// The beam often occupies only a narrow strip. Skip empty glass,
	// leaving a cell on each side for the bilinear filter.
	int left = halo_.width(), right = -1, top = halo_.height(), bottom = -1;
	for (int y = 0; y < halo_.height(); ++y) {
		const auto* row = reinterpret_cast<const QRgb*>(halo_.constScanLine(y));
		for (int x = 0; x < halo_.width(); ++x) {
			if (!row[x]) continue;
			left = std::min(left, x);
			right = std::max(right, x);
			top = std::min(top, y);
			bottom = y;
		}
	}
	if (right < 0) return;
	const double dx = width() / halo_.width(), dy = height() / halo_.height();
	painter->save();
	painter->setClipRect(QRectF((left - 1) * dx, (top - 1) * dy,
	                            (right - left + 3) * dx, (bottom - top + 3) * dy), Qt::IntersectClip);
	painter->setRenderHint(QPainter::SmoothPixmapTransform);
	painter->drawImage(boundingRect(), halo_);
	painter->drawImage(boundingRect(), light_);
	painter->restore();
}
