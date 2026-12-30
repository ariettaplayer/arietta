// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// What the pictures drawn on the graphics card (CityView, LightView) have in common: whether it can draw them. Their
// renderers find out, on the thread that draws, and tell the item at once: waiting for the next time the two meet would
// leave an empty picture for as long as nothing plays.
#include <QQuickRhiItem>

#include <memory>
#include <mutex>

class CardItem : public QQuickRhiItem {
	Q_OBJECT
	QML_ANONYMOUS
	// False once the graphics card has turned out not to be able to draw it. (One that had no room for it is
	// asked again at another size.)
	Q_PROPERTY(bool works READ works NOTIFY worksChanged)
	struct Wire {
		std::mutex lock;
		CardItem* item = nullptr;             // none once it is gone
	};
public:
	explicit CardItem(QQuickItem* parent);
	~CardItem() override;
	bool works() const { return works_; }

	// The renderer's end of it.
	class Teller {
	public:
		void meet(const CardItem* item) { wire_ = item->wire_, said_ = item->works_; }      // in synchronize()
		void tell(bool works, bool ever);                                                    // in render()

	private:
		std::shared_ptr<Wire> wire_;
		bool said_ = true;
	};

signals:
	void worksChanged();

protected:
	void geometryChange(const QRectF& now, const QRectF& before) override;

private:
	void told(bool works, bool ever);
	std::shared_ptr<Wire> wire_ = std::make_shared<Wire>();
	bool works_ = true, ever_ = true;
};
