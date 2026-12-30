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
	// A longer trail and less light. It then stays within what WCAG 2.2 allows of flashing, also with
	// sound that is switched on and off ten times a second (App.TheCalmVectorscopeStaysWithinTheLimitForFlashing).
	Q_PROPERTY(bool calm MEMBER calm_ NOTIFY calmChanged)
public:
	explicit Vectorscope(QQuickItem* parent = nullptr);
	SoundPictures* sound() const { return sound_; }
	void setSound(SoundPictures* sound);
	void paint(QPainter* painter) override;

signals:
	void soundChanged();
	void calmChanged();

private:
	void capture();
	bool may_be_seen();                    // (calm: not where that would be a flash too many)
	static constexpr int kSide = 800;
	QPointer<SoundPictures> sound_;
	QImage light_, halo_, seen_[2];        // what is made of the sound, and what of that is shown
	static constexpr int kParts = 50;
	FlashGate gate_{kParts, kParts, FlashGate::Much};
	std::vector<float> bright_ = std::vector<float>(kParts * kParts);
	quint64 stretch_ = 0;
	double at_ = 0;
	bool calm_ = false;
};
