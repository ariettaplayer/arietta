// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "card_item.h"

CardItem::CardItem(QQuickItem* parent) : QQuickRhiItem(parent) {
	wire_->item = this;
	setAlphaBlending(false);
}

CardItem::~CardItem() {
	std::lock_guard held(wire_->lock);
	wire_->item = nullptr;
}

void CardItem::Teller::tell(bool works, bool ever) {
	if (works == said_ || !wire_) return;
	said_ = works;
	std::lock_guard held(wire_->lock);
	// (What is posted to an item goes with it.)
	if (CardItem* item = wire_->item) QMetaObject::invokeMethod(item, [item, works, ever] { item->told(works, ever); }, Qt::QueuedConnection);
}

void CardItem::told(bool works, bool ever) {
	ever_ = ever;
	if (works_ == works) return;
	works_ = works;
	emit worksChanged();
}

void CardItem::geometryChange(const QRectF& now, const QRectF& before) {
	QQuickRhiItem::geometryChange(now, before);
	if (!works_ && ever_ && now.size() != before.size() && !now.isEmpty()) {
		told(true, true);
		update();
	}
}
