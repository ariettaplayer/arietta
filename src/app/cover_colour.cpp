// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "cover_colour.h"

#include <QFileInfo>
#include <QImageReader>
#include <QQmlEngine>
#include <QQuickAsyncImageProvider>
#include <QUrl>

#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <numbers>

namespace {

double to_linear(double v) { return v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4); }
double to_srgb(double v) { return v <= 0.0031308 ? v * 12.92 : 1.055 * std::pow(v, 1 / 2.4) - 0.055; }

// OKLab (Björn Ottosson, 2020): lightness as the eye has it, and a plane in which hues lie around grey.
struct Lab {
	double l = 0, a = 0, b = 0;
};

Lab to_lab(const QColor& c) {
	const double r = to_linear(c.redF()), g = to_linear(c.greenF()), b = to_linear(c.blueF());
	const double l = std::cbrt(0.4122214708 * r + 0.5363325363 * g + 0.0514459929 * b);
	const double m = std::cbrt(0.2119034982 * r + 0.6806995451 * g + 0.1073969566 * b);
	const double s = std::cbrt(0.0883024619 * r + 0.2817188376 * g + 0.6299787005 * b);
	return {0.2104542553 * l + 0.7936177850 * m - 0.0040720468 * s, 1.9779984951 * l - 2.4285922050 * m + 0.4505937099 * s,
	        0.0259040371 * l + 0.7827717662 * m - 0.8086757660 * s};
}

// The nearest colour a screen has: of the same lightness and hue, with less colour where need be.
QColor from_lab(Lab lab) {
	lab.l = std::clamp(lab.l, 0.0, 1.0);
	for (int tries = 0;; ++tries) {
		const double l = std::pow(lab.l + 0.3963377774 * lab.a + 0.2158037573 * lab.b, 3);
		const double m = std::pow(lab.l - 0.1055613458 * lab.a - 0.0638541728 * lab.b, 3);
		const double s = std::pow(lab.l - 0.0894841775 * lab.a - 1.2914855480 * lab.b, 3);
		const std::array<double, 3> rgb{4.0767416621 * l - 3.3077115913 * m + 0.2309699292 * s, -1.2684380046 * l + 2.6097574011 * m - 0.3413193965 * s,
		                                -0.0041960863 * l - 0.7034186147 * m + 1.7076147010 * s};
		const bool shown = std::all_of(rgb.begin(), rgb.end(), [](double v) { return v >= -0.0005 && v <= 1.0005; });
		if (shown || tries == 40) {
			const auto part = [](double v) { return (float)to_srgb(std::clamp(v, 0.0, 1.0)); };
			return QColor::fromRgbF(part(rgb[0]), part(rgb[1]), part(rgb[2]));
		}
		lab.a *= 0.92;
		lab.b *= 0.92;
	}
}

double luminance(const QColor& c) { return 0.2126 * to_linear(c.redF()) + 0.7152 * to_linear(c.greenF()) + 0.0722 * to_linear(c.blueF()); }

constexpr double kTurn = 2 * std::numbers::pi;
constexpr int kHues = 36;

}  // namespace

QVector3D tone_of(const QImage& cover) {
	if (cover.isNull()) return {};
	const QImage small = cover.scaled(72, 72, Qt::KeepAspectRatio, Qt::SmoothTransformation).convertToFormat(QImage::Format_RGB32);
	// How much of the cover is in each hue, a colour counting by how much of one it is. (Hardly anything
	// that is nearly black: what hue it has there is the picture's coding.)
	std::array<double, kHues> a{}, b{}, much{};
	double seen = 0;
	for (int y = 0; y < small.height(); ++y) {
		const QRgb* line = reinterpret_cast<const QRgb*>(small.constScanLine(y));
		for (int x = 0; x < small.width(); ++x) {
			const Lab lab = to_lab(QColor(line[x]));
			seen += 1;
			const double chroma = std::hypot(lab.a, lab.b);
			if (chroma < 1e-4) continue;
			const double counts = chroma / (lab.l + 0.25) * std::clamp((lab.l - 0.08) / 0.12, 0.0, 1.0);
			double hue = std::atan2(lab.b, lab.a);
			if (hue < 0) hue += kTurn;
			const int at = std::min(kHues - 1, (int)(hue / kTurn * kHues));
			much[at] += counts;
			a[at] += counts * lab.a / chroma;
			b[at] += counts * lab.b / chroma;
		}
	}
	// The third of the circle (thirty degrees to each side) that holds the most.
	const auto around = [](const std::array<double, kHues>& of, int at) {
		double sum = 0;
		for (int k = -3; k <= 3; ++k) sum += of[(at + k + kHues) % kHues] * (1 - std::abs(k) * 0.15);
		return sum;
	};
	int best = 0;
	for (int i = 1; i < kHues; ++i)
		if (around(much, i) > around(much, best)) best = i;
	const double x = around(a, best), y = around(b, best), length = std::hypot(x, y);
	if (seen == 0 || length < 1e-9) return {};
	double tone = std::clamp(around(much, best) / seen / 0.05, 0.0, 1.0);
	// Next to the red of the accent less.
	static const Lab red = to_lab(QColor(QStringLiteral("#FF5A36")));
	const double near = (x * red.a + y * red.b) / (length * std::hypot(red.a, red.b));
	tone *= 1 - 0.35 * std::clamp((near - 0.7) / 0.3, 0.0, 1.0);
	return QVector3D((float)(x / length * tone), (float)(y / length * tone), 0);
}

double contrast_of(const QColor& one, const QColor& other) {
	const double x = luminance(one), y = luminance(other);
	return (std::max(x, y) + 0.05) / (std::min(x, y) + 0.05);
}

QColor Tones::tinted(const QColor& plain, const QVector3D& tone, double lift, double colour) {
	const double length = std::min(1.0, std::hypot((double)tone.x(), (double)tone.y()));
	if (length < 0.004) return plain;
	Lab lab = to_lab(plain);
	lab.l += lift * length;
	// (The plain grounds have a little warmth or cold of their own, which goes as the tone comes.)
	lab.a = lab.a * (1 - length) + colour * tone.x();
	lab.b = lab.b * (1 - length) + colour * tone.y();
	return from_lab(lab);
}

QColor Tones::legible(const QColor& ink, const QColor& ground, double least) {
	if (contrast_of(ink, ground) >= least) return ink;
	Lab lab = to_lab(ink);
	const double step = luminance(ground) < 0.18 ? 0.01 : -0.01;
	QColor now = ink;
	while (lab.l > 0 && lab.l < 1 && contrast_of(now, ground) < least) {
		lab.l += step;
		now = from_lab(lab);
	}
	return now;
}

CoverColour::CoverColour(QObject* parent) : QObject(parent) { pool_.setMaxThreadCount(1); }

CoverColour::~CoverColour() {
	pool_.clear();
	pool_.waitForDone();
}

void CoverColour::set(const QVector3D& tone) {
	if (tone == tone_ && known_now_) return;
	tone_ = tone;
	known_now_ = true;
	emit toneChanged();
}

bool CoverColour::begin(const QString& name) {
	wanted_ = name;
	if (name.isEmpty()) {
		set({});
		return false;
	}
	known_now_ = false;                        // (another picture is said also where its tone is the same)
	if (const auto known = known_.constFind(name); known != known_.constEnd()) {
		set(*known);
		return false;
	}
	pool_.clear();                             // (only the newest one matters)
	return true;
}

void CoverColour::found(const QString& name, const QVector3D& tone) {
	// (A copy of a cover is named after what it was made from; an image beside the music may change under
	// its name, and has its colour of before until the next start.)
	if (known_.size() >= 500) known_.clear();
	known_.insert(name, tone);
	if (name == wanted_) set(tone);
}

void CoverColour::setFile(const QString& file) {
	if (file == file_) return;
	file_ = file;
	emit fileChanged();
	if (!begin(file)) return;
	pool_.start([this, file] {
		QImageReader reader(file);
		if (const QSize full = reader.size(); full.isValid() && std::max(full.width(), full.height()) > 144) reader.setScaledSize(full.scaled(144, 144, Qt::KeepAspectRatio));
		const QVector3D tone = tone_of(reader.read());
		QMetaObject::invokeMethod(this, [this, file, tone] { found(file, tone); }, Qt::QueuedConnection);
	});
}

void CoverColour::setPicture(const QString& address) {
	if (address == picture_) return;
	picture_ = address;
	emit pictureChanged();
	if (!begin(address)) return;
	const QUrl url(address);
	QQmlEngine* engine = qmlEngine(this);
	auto* provider = engine && url.scheme() == QStringLiteral("image") ? dynamic_cast<QQuickAsyncImageProvider*>(engine->imageProvider(url.host())) : nullptr;
	if (!provider) {
		// A picture that is a file, or none that can be asked for.
		if (url.isLocalFile()) {
			pool_.start([this, address, file = url.toLocalFile()] {
				const QVector3D tone = tone_of(QImageReader(file).read());
				QMetaObject::invokeMethod(this, [this, address, tone] { found(address, tone); }, Qt::QueuedConnection);
			});
			return;
		}
		return found(address, {});
	}
	// What stands behind the provider's name, as Qt Quick hands it on.
	const QString id = url.toString(QUrl::RemoveScheme | QUrl::RemoveAuthority).mid(1);
	QQuickImageResponse* answer = provider->requestImageResponse(id, QSize(160, 160));
	connect(answer, &QQuickImageResponse::finished, this, [this, address, answer] {
		const std::unique_ptr<QQuickTextureFactory> made(answer->errorString().isEmpty() ? answer->textureFactory() : nullptr);
		const QImage image = made ? made->image() : QImage();
		pool_.start([this, address, image] {
			const QVector3D tone = tone_of(image);
			QMetaObject::invokeMethod(this, [this, address, tone] { found(address, tone); }, Qt::QueuedConnection);
		});
	}, Qt::QueuedConnection);
	connect(answer, &QQuickImageResponse::finished, answer, &QObject::deleteLater, Qt::QueuedConnection);
}
