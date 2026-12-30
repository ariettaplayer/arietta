// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// What a shader of the Visuals page draws from (VisualsPage.qml): numbers of SoundPictures as a small texture, a row for each line of
// them, brought up to date with the sound. A number from 0 to 1 is a texel, its red the high eight bits of sixteen, its green the
// low ones. Older rows are what was shown then, taken at even steps of the sound's own time; nothing in them is made up.
#include <QImage>
#include <QPointer>
#include <QQuickItem>
#include <QtQml/qqmlregistration.h>

#include <memory>

#include "sound_pictures.h"

class SoundRows : public QQuickItem {
	Q_OBJECT
	QML_ELEMENT
	Q_PROPERTY(SoundPictures* sound READ sound WRITE setSound NOTIFY soundChanged)
	Q_PROPERTY(Of of MEMBER of_ NOTIFY ofChanged)
	Q_PROPERTY(int rows READ rows NOTIFY moved)              // how many of them have something in them yet, for each channel
	Q_PROPERTY(qreal phase READ phase NOTIFY moved)          // how far the time is on from the second row to the next step, 0..1
public:
	enum Of {
		Bars,             // 48 bars; and their peaks
		Lines,            // the oscilloscope's two lines: 500 places, 0 at the top; now, and kLines - 1 times before
		Spectra           // each channel's spectrum, 120 bands: now, the highest (which waits for half a second and comes down), and kSpectra - 2 times before
	};
	Q_ENUM(Of)
	static constexpr int kLines = 4, kSpectra = 16;
	static constexpr double kLineStep = 0.09, kSpectraStep = 0.045;         // seconds from one to the next

	explicit SoundRows(QQuickItem* parent = nullptr);
	~SoundRows() override;
	SoundPictures* sound() const { return sound_; }
	void setSound(SoundPictures* sound);
	int rows() const { return rows_; }
	qreal phase() const { return phase_; }
	const QImage& image() const { return image_; }
	// (Of the image, for the tests.)
	static double value(const QImage& image, int x, int row);

	bool isTextureProvider() const override { return true; }
	QSGTextureProvider* textureProvider() const override;

signals:
	void soundChanged();
	void ofChanged();
	void moved();

protected:
	QSGNode* updatePaintNode(QSGNode* node, UpdatePaintNodeData*) override;
	void releaseResources() override;

private:
	class Provider;
	void capture();
	void drop();
	QPointer<SoundPictures> sound_;
	Of of_ = Bars;
	QImage image_;
	quint64 stretch_ = 0;
	double at_ = 0, since_ = 0;
	int rows_ = 0;
	qreal phase_ = 0;
	std::vector<float> held_, held_for_;       // (Spectra: the highest, and since when)
	mutable Provider* provider_ = nullptr;     // of the thread that draws
};
