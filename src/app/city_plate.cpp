// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// The pictures of the three places (scenes/, made by tools/scene_map.py), and Arietta's own signs in it.
#include <QFile>
#include <QPainter>
#include <QPainterPath>

#include "city_scene.h"

namespace city {
namespace {
QColor mixed(QColor a, QColor b, double t) {
	return QColor::fromRgbF(float(a.redF() + (b.redF() - a.redF()) * t), float(a.greenF() + (b.greenF() - a.greenF()) * t), float(a.blueF() + (b.blueF() - a.blueF()) * t));
}

void tube(QPainter& p, const QPainterPath& path, QColor ink, double width) {
	p.setBrush(Qt::NoBrush);
	p.setPen(QPen(ink, width, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
	p.drawPath(path);
	p.setPen(QPen(mixed(ink, Qt::white, 0.75), width * 0.4, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
	p.drawPath(path);
}

// The mark of Arietta in a square of 1, the double bar apart.
void mark(QPainterPath& a, QPainterPath& bars) {
	a.moveTo(0.07, 0.94);
	a.lineTo(0.31, 0.12);
	a.lineTo(0.69, 0.12);
	a.lineTo(0.93, 0.94);
	for (double y : {0.52, 0.74}) {
		bars.moveTo(0.36, y);
		bars.lineTo(0.64, y);
	}
}

// Letters of single strokes, as a tube of glass is bent; each in a box of 1 by 1.
QPainterPath letters(const char* text, double x, double y, double wide, double high, double step) {
	QPainterPath all;
	for (const char* c = text; *c; ++c) {
		const auto to = [&](double u, double v) { return QPointF(x + u * wide, y + v * high); };
		const auto line = [&](std::initializer_list<std::pair<double, double>> points) {
			bool first = true;
			for (const auto& [u, v] : points) first ? all.moveTo(to(u, v)) : all.lineTo(to(u, v)), first = false;
		};
		switch (*c) {
		case 'A': line({{0, 1}, {0.3, 0}, {0.7, 0}, {1, 1}}); line({{0.27, 0.48}, {0.73, 0.48}}); line({{0.27, 0.72}, {0.73, 0.72}}); break;
		case 'R': line({{0.08, 1}, {0.08, 0}, {0.72, 0}, {0.92, 0.16}, {0.92, 0.40}, {0.72, 0.56}, {0.08, 0.56}}); line({{0.52, 0.56}, {0.95, 1}}); break;
		case 'I': line({{0.5, 0}, {0.5, 1}}); break;
		case 'E': line({{0.9, 0}, {0.12, 0}, {0.12, 1}, {0.9, 1}}); line({{0.12, 0.5}, {0.78, 0.5}}); break;
		case 'T': line({{0.02, 0}, {0.98, 0}}); line({{0.5, 0}, {0.5, 1}}); break;
		}
		x += *c == 'I' ? step * 0.52 : step;
		if (c[1] == 'I') x -= step * 0.24;
	}
	return all;
}

QImage scene(int place, const char* name) {
	return QImage(QStringLiteral(":/arietta/scenes/") + QLatin1String(place == Harbour ? "harbour-" : place == Sign ? "sign-" : "boulevard-") + QLatin1String(name)).convertToFormat(QImage::Format_RGBA8888);
}
}  // namespace

QImage dark(int place) { return scene(place, "dark.jpg"); }
QImage full(int place) { return scene(place, "full.jpg"); }
QImage map(int place) { return scene(place, "map.png"); }

QImage signs(int place) {
	QImage image(kWide, kHigh, QImage::Format_RGBA8888_Premultiplied);
	image.fill(Qt::black);
	if (place == Sign) return image;
	QPainter p(&image);
	p.setRenderHint(QPainter::Antialiasing);
	if (place == Harbour) {
		// The mark on the sign of each bank, and under it the steps of a meter (city.frag lights them).
		for (int side = 0; side < 2; ++side) {
			const double x = side ? 2104 : 290, y = side ? 277 : 192;
			const QColor ink = side ? QColor(255, 60, 170) : QColor(50, 215, 245);
			QPainterPath a, bars;
			mark(a, bars);
			QTransform t;
			t.translate(x + 20, y + 14);
			t.scale(60, 62);
			tube(p, t.map(a), QColor(255, 236, 214), 4.5);
			tube(p, t.map(bars), QColor(255, 84, 44), 5);
			p.setPen(Qt::NoPen);
			for (int i = 0; i < 12; ++i) {
				p.setBrush(i < 10 ? ink : QColor(255, 120, 50));
				p.drawRoundedRect(QRectF(x + 18, y + 320 - 19 * i, 64, 10), 3, 3);
			}
		}
		return image;
	}
	// The name on the bridge.
	tube(p, letters("ARIETTA", 1183, 772, 40, 64, 51), QColor(255, 60, 150), 7);
	// The mark on the house at the left.
	const QRectF box(322, 738, 122, 118);
	QPainterPath frame, a, bars;
	frame.addRoundedRect(box, 9, 9);
	tube(p, frame, QColor(60, 225, 240), 5);
	mark(a, bars);
	QTransform t;
	t.translate(box.x() + 20, box.y() + 14);
	t.scale(82, 88);
	tube(p, t.map(a), QColor(255, 236, 214), 6);
	tube(p, t.map(bars), QColor(255, 84, 44), 7);
	return image;
}
}  // namespace city
