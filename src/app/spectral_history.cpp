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
}  // namespace

SpectralHistory::SpectralHistory(QQuickItem* parent) : QQuickPaintedItem(parent) {
	setOpaquePainting(true);
	setSmooth(true);
	connect(this, &QQuickItem::visibleChanged, this, [this] { if (isVisible()) update(); });
}

void SpectralHistory::append(quint64 stretch, double seconds, const QList<qreal>& bands) {
	if (bands.isEmpty()) return;
	// Eight seconds across. Count audio time, so pauses freeze the picture
	// and a slower display does not change the speed at which it travels.
	const qint64 now = qRound64(seconds * 60);
	const int height = int(bands.size());
	if (height != history_.height() || stretch != stretch_ || now < column_ || now - column_ >= kColumns) {
		history_ = QImage(kColumns, height, QImage::Format_RGB32);
		history_.fill(floor_colour);
		setTextureSize(history_.size());
		next_ = 0;
		stretch_ = stretch;
		column_ = now - 1;
	}
	if (now == column_) return;
	const int count = int(now - column_);
	for (int y = 0; y < height; ++y) {
		auto* row = reinterpret_cast<QRgb*>(history_.scanLine(height - 1 - y));
		const auto colour = palette[qRound(std::clamp(bands[y], 0., 1.) * 255)];
		for (int i = 0; i < count; ++i) row[(next_ + i) % kColumns] = colour;
	}
	next_ = (next_ + count) % kColumns;
	column_ = now;
	if (isVisible()) update();
}

void SpectralHistory::paint(QPainter* painter) {
	if (history_.isNull()) {
		painter->fillRect(boundingRect(), QColor::fromRgb(floor_colour));
		return;
	}
	// Unwrap the ring into the texture without shifting a whole image on every tick.
	const double seam = width() * (kColumns - next_) / kColumns;
	painter->drawImage(QRectF(0, 0, seam, height()), history_, QRectF(next_, 0, kColumns - next_, history_.height()));
	if (next_) painter->drawImage(QRectF(seam, 0, width() - seam, height()), history_, QRectF(0, 0, next_, history_.height()));
}
