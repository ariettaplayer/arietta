// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "light_view.h"

#include "landscape_light.h"
#include "stars_light.h"
#include "strings_light.h"

class LightRenderer : public QQuickRhiItemRenderer {
public:
	explicit LightRenderer(const LightPlan& plan) : plan_(plan) {}
	void initialize(QRhiCommandBuffer*) override { scene_.init(rhi(), renderTarget()->renderPassDescriptor(), plan_); }
	void synchronize(QQuickRhiItem* item) override {
		auto* view = static_cast<LightView*>(item);
		teller_.meet(view);
		if (view->maker_ && view->art_) view->maker_->look(*view->art_);         // (it has heard what there is by now)
		if (view->maker_) view->maker_->fill(frame_, QSizeF(renderTarget() ? renderTarget()->pixelSize() : view->size().toSize()));
	}
	void render(QRhiCommandBuffer* cb) override {
		scene_.draw(cb, renderTarget(), frame_);
		teller_.tell(scene_.works(), scene_.ever());
	}

private:
	LightScene scene_;
	LightPlan plan_;
	LightFrame frame_;
	CardItem::Teller teller_;
};

LightView::LightView(QQuickItem* parent) : CardItem(parent) {
	// (Where nothing plays any more no change of the sound would come.)
	connect(this, &CardItem::worksChanged, this, &LightView::capture);
}

LightView::~LightView() = default;

void LightView::setPicture(int picture) {
	if (maker_) return;
	picture_ = picture;
	if (picture == Landscape) maker_ = std::make_unique<LandscapeLight>();
	else if (picture == Strings) maker_ = std::make_unique<StringsLight>();
	else if (picture == Stars) maker_ = std::make_unique<StarsLight>();
	if (maker_) setAlphaBlending(maker_->plan().clear);
}

QQuickRhiItemRenderer* LightView::createRenderer() { return new LightRenderer(maker_ ? maker_->plan() : LightPlan{}); }

void LightView::capture() {
	if (!sound_ || !maker_ || !works()) return;
	maker_->follow(*sound_);
	update();
}
