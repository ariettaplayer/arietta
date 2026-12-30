// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// "Neon Boulevard" in the window (city_scene.h), fed with what is heard.
#include <QPointer>
#include <QQuickRhiItem>
#include <QtQml/qqmlregistration.h>

#include "card_item.h"
#include "city_scene.h"
#include "sound_pictures.h"

class CityView : public CardItem {
	Q_OBJECT
	QML_ELEMENT
	Q_PROPERTY(SoundPictures* sound MEMBER sound_)
	Q_PROPERTY(int place MEMBER place_)                 // city::Place, set once

public:
	explicit CityView(QQuickItem* parent = nullptr);
	QQuickRhiItemRenderer* createRenderer() override;
	// Whenever the sound has moved on. (Nothing is worked out while the card cannot draw it; once it can again, what is heard then.)
	Q_INVOKABLE void capture();
	const CityLight& light() const { return light_; }
	// Where Soundstage's bands lie in a picture of that size.
	Q_INVOKABLE static QRectF plot(qreal wide, qreal high);

protected:
	void geometryChange(const QRectF& now, const QRectF& before) override;

private:
	friend class CityRenderer;
	QPointer<SoundPictures> sound_;
	CityLight light_;
	int place_ = city::Boulevard;
};
