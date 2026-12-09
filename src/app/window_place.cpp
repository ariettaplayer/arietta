// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/window_place.h"

#include <algorithm>

WindowStart window_start(const QVariantMap& kept, const QList<QRect>& screens, bool can_place, QSize first, QSize least) {
	WindowStart start;
	const int w = kept.value(QStringLiteral("width")).toInt(), h = kept.value(QStringLiteral("height")).toInt();
	const bool sized = w > 0 && h > 0;
	start.size = sized ? QSize(w, h) : first;
	start.maximized = kept.value(QStringLiteral("maximized")).toBool();
	if (screens.isEmpty()) return start;
	// The screen it was on: the one that holds the middle of its top (where it is taken hold of).
	QRect screen = screens.first();
	bool on_a_screen = false;
	if (can_place && sized && kept.contains(QStringLiteral("x")) && kept.contains(QStringLiteral("y"))) {
		const QPoint top(kept.value(QStringLiteral("x")).toInt() + w / 2, kept.value(QStringLiteral("y")).toInt() + 10);
		for (const QRect& s : screens)
			if (s.contains(top)) {
				screen = s;
				on_a_screen = true;
				break;
			}
	}
	// Never larger than its screen; a first start leaves a margin round it.
	const QSize room = sized ? screen.size() : QSize(screen.width() * 9 / 10, screen.height() * 9 / 10);
	start.size = start.size.boundedTo(room).expandedTo(least);
	if (on_a_screen) {
		QPoint at(kept.value(QStringLiteral("x")).toInt(), kept.value(QStringLiteral("y")).toInt());
		at.setX(std::max(screen.left(), std::min(at.x(), screen.left() + screen.width() - start.size.width())));
		at.setY(std::max(screen.top(), std::min(at.y(), screen.top() + screen.height() - start.size.height())));
		start.at = at;
	}
	return start;
}

QVariantMap window_kept(const QRect& normal, bool placed, bool maximized) {
	QVariantMap kept{{QStringLiteral("width"), normal.width()}, {QStringLiteral("height"), normal.height()}, {QStringLiteral("maximized"), maximized}};
	if (placed) {
		kept[QStringLiteral("x")] = normal.x();
		kept[QStringLiteral("y")] = normal.y();
	}
	return kept;
}
