// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QImage>
#include <QQuickPaintedItem>
#include <QtQml/qqmlregistration.h>

// A small, fixed-size texture, even in a full-screen window. The newest sound
// is on the right, with bass below and high frequencies above.
class SpectralHistory : public QQuickPaintedItem {
	Q_OBJECT
	QML_ELEMENT
public:
	explicit SpectralHistory(QQuickItem* parent = nullptr);
	void paint(QPainter* painter) override;
	Q_INVOKABLE void append(quint64 stretch, double seconds, const QList<qreal>& bands);

private:
	static constexpr int kColumns = 480;
	QImage history_;
	int next_ = 0;
	quint64 stretch_ = 0;
	qint64 column_ = -1;
};
