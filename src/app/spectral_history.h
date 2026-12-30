// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QImage>
#include <QQuickPaintedItem>
#include <QtQml/qqmlregistration.h>

#include <vector>

#include "flash_limit.h"

// A small, fixed-size texture, even in a full-screen window. The newest sound
// is on the right. The left channel above, the right one below it, each with
// its bass at the foot and its high frequencies at the top.
class SpectralHistory : public QQuickPaintedItem {
	Q_OBJECT
	QML_ELEMENT
	Q_PROPERTY(qreal gap MEMBER gap_ NOTIFY gapChanged)             // between the two, in pixels
	Q_PROPERTY(bool calm MEMBER calm_)            // darker, or standing still, where it would flash too much (flash_limit.h)
	Q_PROPERTY(qreal screen MEMBER screen_)       // how wide the screen is that this is a part of (what one sees at once is a third of that)
public:
	explicit SpectralHistory(QQuickItem* parent = nullptr);
	void paint(QPainter* painter) override;
	// (`now`: the time by the clock, `seconds` by the sound. `top`: how high the bands reach; with another all begins anew.)
	Q_INVOKABLE void append(quint64 stretch, double seconds, const QList<qreal>& left, const QList<qreal>& right, double top, double now);
signals:
	void gapChanged();

private:
	static constexpr int kColumns = 480;
	QImage history_;
	int next_ = 0;
	quint64 stretch_ = 0;
	qint64 column_ = -1;
	double top_ = 0, gap_ = 0;
	bool calm_ = true;
	static constexpr int kDown = 120, kRows = 240, kAcross = kColumns / 2;
	// (A place on the screen sees what every other place in its row has seen before.)
	FlashLimit limit_{1, kDown, 1, FlashLimit::Passes};
	std::vector<float> light_ = std::vector<float>(kDown);
	// What is on the screen, which moves on only where that is not a flash too many: `history_` as it was then. And
	// how bright each column of that is, band by band.
	QImage shown_;
	int from_ = 0;
	std::vector<std::array<float, kRows>> past_ = std::vector<std::array<float, kRows>>(kColumns);
	std::vector<float> all_ = std::vector<float>(kAcross * kRows);
	// (Row by row of the picture: on a screen that is taller than it is wide each of them is taller than a cell of the meter, and
	// a lit one beside a dark one is no two of half the light.)
	FlashGate gate_{kAcross, kRows, FlashGate::Little};
	double screen_ = 0;
};
