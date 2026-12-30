// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The pictures made of light (light_scene.h) in the window, fed with what is heard.
#include <QPointer>
#include <QQuickRhiItem>
#include <QtQml/qqmlregistration.h>

#include <memory>

#include "card_item.h"
#include "light_scene.h"
#include "sound_pictures.h"
#include "stereo_art.h"

// What one of them is made of, by what is heard.
class LightMaker {
public:
	virtual ~LightMaker() = default;
	virtual LightPlan plan() const = 0;
	// Moves on to what is heard now.
	virtual void follow(const SoundPictures&) {}
	// The same for one that is worked out where it is painted if there is no card: takes it from there.
	virtual void look(const StereoArt&) {}
	// For a picture so large, in pixels.
	virtual void fill(LightFrame& frame, QSizeF size) const = 0;
};

class LightView : public CardItem {
	Q_OBJECT
	QML_ELEMENT
	Q_PROPERTY(SoundPictures* sound MEMBER sound_)
	Q_PROPERTY(StereoArt* art MEMBER art_)
	Q_PROPERTY(int picture READ picture WRITE setPicture)        // set once
public:
	enum Picture { Landscape, Strings, Stars };
	Q_ENUM(Picture)
	explicit LightView(QQuickItem* parent = nullptr);
	~LightView() override;
	QQuickRhiItemRenderer* createRenderer() override;
	// Whenever the sound has moved on. (Nothing is worked out while the card cannot draw it; once it can again, what is heard then.)
	Q_INVOKABLE void capture();
	int picture() const { return picture_; }
	void setPicture(int picture);
	const LightMaker* maker() const { return maker_.get(); }

private:
	friend class LightRenderer;
	QPointer<SoundPictures> sound_;
	QPointer<StereoArt> art_;
	std::unique_ptr<LightMaker> maker_;
	int picture_ = -1;
};
