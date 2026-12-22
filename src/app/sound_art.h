// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QImage>
#include <QQuickPaintedItem>
#include <QtQml/qqmlregistration.h>

#include <array>
#include <deque>

#include "sound_pictures.h"

// One instance for the visible picture, owned by its Loader. The only clock
// is the position of the sound at the output, including when it stands still.
class SoundArt : public QQuickPaintedItem {
	Q_OBJECT
	QML_ELEMENT
public:
	enum Picture { Landscape, MagneticField, NeonHarbour };
	Q_ENUM(Picture)
	explicit SoundArt(QQuickItem* parent = nullptr);
	Q_INVOKABLE void capture(SoundPictures* sound, int picture);
	void paint(QPainter* painter) override;

private:
	void landscape();
	void drawLight();
	void harbour();
	static constexpr int lightWidth = 1280, lightHeight = 720;
	std::array<float, SoundPictures::kBands> leftSpectrum_{}, rightSpectrum_{};
	int picture_ = -1;
	quint64 stretch_ = 0;
	double at_ = 0, phase_ = 0;
	std::array<float, 3> average_{};
	float bass_ = 0, middle_ = 0, treble_ = 0, balance_ = 0, kick_ = 0;
	QImage image_, skyline_;
	struct Ridge {
		double time;
		std::array<float, SoundPictures::kBands> heights;
	};
	std::deque<Ridge> ridges_;
};
