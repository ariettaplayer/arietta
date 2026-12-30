// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "city_view.h"

class CityRenderer : public QQuickRhiItemRenderer {
public:
	explicit CityRenderer(int place) : place_(place) {}
	void initialize(QRhiCommandBuffer*) override { scene_.init(rhi(), renderTarget()->renderPassDescriptor(), place_); }
	void synchronize(QQuickRhiItem* item) override {
		auto* view = static_cast<CityView*>(item);
		teller_.meet(view);
		light_ = view->light_;
	}
	void render(QRhiCommandBuffer* cb) override {
		scene_.draw(cb, renderTarget(), light_);
		teller_.tell(scene_.works(), scene_.ever());
	}

private:
	City scene_;
	int place_;
	CityLight light_;
	CardItem::Teller teller_;
};

CityView::CityView(QQuickItem* parent) : CardItem(parent) {
	// (Where nothing plays any more no change of the sound would come.)
	connect(this, &CardItem::worksChanged, this, &CityView::capture);
}

QQuickRhiItemRenderer* CityView::createRenderer() { return new CityRenderer(place_); }

void CityView::capture() {
	if (!sound_ || !works()) return;
	if (place_ == city::Stage) light_.plot = CityLight::plot_of(std::max(1.0, width()), std::max(1.0, height()));
	light_.follow(*sound_, place_ == city::Stage);
	update();
}

// The scale beside it goes by the size there is now; paused, no change of the sound comes to bring the bands along.
void CityView::geometryChange(const QRectF& now, const QRectF& before) {
	CardItem::geometryChange(now, before);
	if (place_ != city::Stage || now.size() == before.size() || now.isEmpty()) return;
	light_.plot = CityLight::plot_of(std::max(1.0, now.width()), std::max(1.0, now.height()));
	update();
}

QRectF CityView::plot(qreal wide, qreal high) {
	const auto of = CityLight::plot_of(std::max(1.0, wide), std::max(1.0, high));
	return {of[0] * wide, of[1] * high, of[2] * wide, of[3] * high};
}
