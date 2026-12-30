// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "spectral_history.h"

#include <QPainter>

#include <algorithm>
#include <array>
#include <cmath>

namespace {
// Quiet partials are indigo. Stronger ones grow through violet and signal red
// to warm paper. The same intensity always has the same colour.
constexpr QRgb floor_colour = 0xff101017;
const auto palette = [] {
	constexpr QRgb stops[] = {floor_colour, 0xff191930, 0xff353273, 0xff7954b2, 0xffd06594, 0xffff7047, 0xffffbd72, 0xfffff2da};
	std::array<QRgb, 256> colours{};
	for (int i = 0; i < 256; ++i) {
		const double x = i * 7. / 255;
		const int k = std::min(int(x), 6);
		auto between = [&](int a, int b) { return qRound(a + (b - a) * (x - k)); };
		const QRgb a = stops[k], b = stops[k + 1];
		colours[i] = qRgb(between(qRed(a), qRed(b)), between(qGreen(a), qGreen(b)), between(qBlue(a), qBlue(b)));
	}
	return colours;
}();
// The relative luminance of each, and the same colours so dark that they may come and go as often as they like.
const auto lights = [] {
	std::array<float, 256> light{};
	for (size_t i = 0; i < light.size(); ++i) {
		const QColor c = QColor::fromRgb(palette[i]);
		const auto linear = [](float v) { return v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f); };
		light[i] = 0.2126f * linear(c.redF()) + 0.7152f * linear(c.greenF()) + 0.0722f * linear(c.blueF());
	}
	return light;
}();
const auto dark = [] {
	auto colours = palette;
	for (size_t i = 0; i < colours.size(); ++i) {
		const double less = std::min(1., std::pow(0.085 / lights[i], 1 / 2.3));
		colours[i] = qRgb(int(qRed(palette[i]) * less), int(qGreen(palette[i]) * less), int(qBlue(palette[i]) * less));
	}
	return colours;
}();
}  // namespace

SpectralHistory::SpectralHistory(QQuickItem* parent) : QQuickPaintedItem(parent) {
	setOpaquePainting(true);
	setSmooth(true);
	connect(this, &QQuickItem::visibleChanged, this, [this] { if (isVisible()) update(); });
}

void SpectralHistory::append(quint64 stretch, double seconds, const QList<qreal>& left, const QList<qreal>& right, double top, double clock) {
	if (left.isEmpty() || left.size() != right.size()) return;
	// Eight seconds across. Count audio time, so pauses freeze the picture
	// and a slower display does not change the speed at which it travels.
	const qint64 now = qRound64(seconds * 60);
	const int bands = int(left.size()), height = 2 * bands;
	if (height != history_.height() || top != top_ || stretch != stretch_ || now < column_ || now - column_ >= kColumns) {
		history_ = QImage(kColumns, height, QImage::Format_RGB32);
		history_.fill(floor_colour);
		setTextureSize(history_.size());
		next_ = 0;
		for (auto& column : past_) column.fill(0);
		stretch_ = stretch;
		top_ = top;
		column_ = now - 1;
	}
	if (now == column_) return;
	const int count = int(now - column_);
	// (A little darker below the loudest: the lines stand out of what is broad, and drums passing by are no flashing.)
	std::vector<int> of(static_cast<size_t>(height));              // from the top down
	for (int y = 0; y < height; ++y) of[size_t(y)] = qRound(std::pow(std::clamp(y < bands ? left[bands - 1 - y] : right[height - 1 - y], 0., 1.), 1.2) * 255);
	// How bright that is, so many places down.
	const auto light = [&](auto& to, float most) {
		std::fill(to.begin(), to.end(), 0.f);
		const int down = int(to.size());
		for (int y = 0; y < height; ++y) to[size_t(y * down / height)] += std::min(most, lights[size_t(of[size_t(y)])]) * down / float(height);
	};
	bool hold = false;
	if (calm_) {
		light(light_, 1);
		if (const double wide = std::max(screen_, width()), tall = this->height(); wide > 0 && tall > 0) limit_.shape(tall / wide), gate_.field(wide / 3 / width(), wide / 4 / tall);
		hold = limit_.holds(clock, light_);
	}
	const auto& colours = hold ? dark : palette;
	for (int y = 0; y < height; ++y) {
		auto* row = reinterpret_cast<QRgb*>(history_.scanLine(y));
		for (int i = 0; i < count; ++i) row[(next_ + i) % kColumns] = colours[size_t(of[size_t(y)])];
	}
	std::array<float, kRows> bright;
	light(bright, hold ? 0.085f : 1);
	for (int i = 0; i < count; ++i) past_[size_t((next_ + i) % kColumns)] = bright;
	next_ = (next_ + count) % kColumns;
	column_ = now;
	// (Every other column: a cell of the meter is one and a half of them wide, and two taken together change less than that.)
	if (calm_)
		for (int x = 0; x < kAcross; ++x) {
			const auto& column = past_[size_t(next_ + 2 * x) % kColumns];
			for (int y = 0; y < kRows; ++y) all_[size_t(y * kAcross + x)] = column[size_t(y)];
		}
	if (!calm_ || gate_.lets(clock, all_)) shown_ = history_, from_ = next_;
	if (isVisible()) update();
}

void SpectralHistory::paint(QPainter* painter) {
	painter->fillRect(boundingRect(), QColor::fromRgb(floor_colour));
	if (shown_.isNull()) return;
	// Unwrap the ring into the texture without shifting a whole image on every tick.
	const double seam = width() * (kColumns - from_) / kColumns, half = shown_.height() / 2., high = (height() - gap_) / 2;
	for (int c = 0; c < 2; ++c) {
		const double y = c * (high + gap_);
		painter->drawImage(QRectF(0, y, seam, high), shown_, QRectF(from_, c * half, kColumns - from_, half));
		if (from_) painter->drawImage(QRectF(seam, y, width() - seam, high), shown_, QRectF(0, c * half, from_, half));
	}
}
