// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QImage>
#include <QPointer>
#include <QQuickPaintedItem>
#include <QtQml/qqmlregistration.h>

#include "sound_pictures.h"

// A phosphor display. Accumulate light where the trace passes and fade it
// in audio time. No work or connection to the analyser outside this view.
class Vectorscope : public QQuickPaintedItem {
	Q_OBJECT
	QML_ELEMENT
	Q_PROPERTY(SoundPictures* sound READ sound WRITE setSound NOTIFY soundChanged)
public:
	explicit Vectorscope(QQuickItem* parent = nullptr);
	SoundPictures* sound() const { return sound_; }
	void setSound(SoundPictures* sound);
	void paint(QPainter* painter) override;

signals:
	void soundChanged();

private:
	void capture();
	static constexpr int kSide = 800;
	QPointer<SoundPictures> sound_;
	QImage light_, halo_;
	quint64 stretch_ = 0;
	double at_ = 0;
};
