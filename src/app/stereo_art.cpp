// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "stereo_art.h"

#include <QPainter>
#include <QPainterPath>

#include <algorithm>
#include <unordered_map>
#include <vector>
#include <cmath>

namespace {
// The page's colours: the night, paper, signal red, and the two channels as the scopes draw them.
struct Colour {
	float r, g, b;
	Colour operator*(float f) const { return {r * f, g * f, b * f}; }
	Colour operator+(Colour c) const { return {r + c.r, g + c.g, b + c.b}; }
};
constexpr Colour paper{0.953f, 0.937f, 0.906f}, signalRed{1.f, 0.353f, 0.212f};
constexpr Colour leftInk{1.f, 0.506f, 0.361f}, rightInk{0.384f, 0.875f, 0.808f};
constexpr QRgb ground = 0xff131316;
constexpr int discSize = 960;
constexpr QSize stageSize(1280, 720), skySize(800, 800);

Colour mix(Colour a, Colour b, float f) { return a * (1 - f) + b * f; }
float unit(float x) { return std::clamp(x, 0.f, 1.f); }
float ease(float from, float to, float x) {
	const float t = unit((x - from) / (to - from));
	return t * t * (3 - 2 * t);
}
float follow(double dt, double seconds) { return float(1 - std::exp(-dt / seconds)); }

// How much a band stands out, 0 at the floor, 1 at full scale: its power against -78 dB, tilted
// up 3 dB an octave from 1 kHz as the spectrum on the page is, so that music lies about flat.
float standing(double power, int band, int bands) {
	const double hz = 20 * std::pow(1000.0, (band + 0.5) / bands);
	const double db = 10 * std::log10(power + 1e-14) + 3 * std::log2(hz / 1000);
	return unit(float((db + 78) / 72));
}

QColor colour(Colour c, float alpha) {
	return QColor::fromRgbF(unit(c.r), unit(c.g), unit(c.b), unit(alpha));
}
}

StereoArt::StereoArt(QQuickItem* parent) : QQuickPaintedItem(parent) {
	setOpaquePainting(true);
	setSmooth(true);
}

void StereoArt::setSound(SoundPictures* sound) {
	if (sound_ == sound) return;
	if (sound_) disconnect(sound_, &SoundPictures::changed, this, &StereoArt::capture);
	sound_ = sound;
	clear();
	stretch_ = 0;
	if (sound_) {
		connect(sound_, &SoundPictures::changed, this, &StereoArt::capture);
		capture();
	}
	update();
	emit soundChanged();
}

void StereoArt::setPicture(int picture) {
	if (picture_ == picture) return;
	picture_ = picture;
	plate_ = {};
	stretch_ = 0;
	clear();
	update();
	emit pictureChanged();
}

void StereoArt::clear() {
	// Keep the cached scales and the item texture at the same resolution.
	switch (picture_) {
	case Vinyl: setTextureSize(QSize(discSize, discSize)); break;
	case Constellation: setTextureSize(skySize); break;
	case Soundstage: setTextureSize(stageSize); break;
	case Resonance: setTextureSize(QSize(960, 540)); break;
	}
	trails_.clear();
	for (auto& side : reflection_) side.fill(0);
	pan_.fill(0);
	seen_.fill(0);
	amp_.fill(0);
	level_.fill(0);
	lately_.fill(0);
	glow_.fill(0);
	held_.fill(0);
}

void StereoArt::capture() {
	if (!sound_) return;
	if (sound_->silent()) {
		if (stretch_) {
			stretch_ = 0;
			clear();
			update();
		}
		return;
	}
	const double now = sound_->position();
	const bool reset = stretch_ != sound_->stretch() || now < at_ || now - at_ > 0.5;
	if (!reset && now <= at_) return;   // paused: the picture stands
	if (reset) clear();
	const double dt = reset ? 1.0 / 60 : now - at_;
	at_ = now;
	stretch_ = sound_->stretch();
	switch (picture_) {
	case Soundstage: soundstage(dt); break;
	case Resonance: resonance(dt); break;
	case Constellation: constellation(dt); break;
	case Vinyl: vinyl(dt); break;
	}
	update();
}

// Each band at its balance, (R - L) / (R + L) of its power across. Only bands that stand out
// of the floor move their place: a weak one fades where it was before its balance (two kinds of
// noise) can wander. The light fades in a sixth of a second, which leaves a short trail.
void StereoArt::soundstage(double dt) {
	const auto& pl = sound_->power(0);
	const auto& pr = sound_->power(1);
	if (int(pl.size()) != SoundPictures::kBands) return;
	// Store observations, not a screen-sized decay buffer. Limit both the
	// time window and the point count on high refresh rate displays.
	trails_.push_back({at_, {}});
	while (at_ - trails_.front().time > 0.52 || trails_.size() > 64) trails_.pop_front();
	const float move = follow(dt, 0.05);
	for (int b = 0; b < SoundPictures::kBands; ++b) {
		const double l = pl[size_t(b)], r = pr[size_t(b)];
		const float v = standing((l + r) / 2, b, SoundPictures::kBands);
		const float sure = ease(0.28f, 0.5f, v);
		// A band seen anew stands where it is heard at once; one seen before moves there.
		if (l + r > 1e-14) pan_[size_t(b)] += (seen_[size_t(b)] < 0.05f ? sure : move * sure) * (float((r - l) / (r + l)) - pan_[size_t(b)]);
		seen_[size_t(b)] += (sure - seen_[size_t(b)]) * follow(dt, sure > seen_[size_t(b)] ? 0.03 : 0.12);
		const float bright = seen_[size_t(b)] * v * v;
		trails_.back().bands[size_t(b)] = {pan_[size_t(b)], bright};
	}
}

// A string for every two bands. An attack (the band rising over what it has been lately) sets it
// ringing at once; a held note keeps it at a little of that; after the note it dies away, a low
// string in a second and a half, a high one in under half a second, so a chord fades unevenly.
// Nothing here moves at the string's own frequency: the picture is the blur a string makes.
void StereoArt::resonance(double dt) {
	const auto& pl = sound_->power(0);
	const auto& pr = sound_->power(1);
	if (int(pl.size()) != SoundPictures::kBands) return;
	constexpr int per = SoundPictures::kBands / kStrings;
	const float slow = follow(dt, 0.35), quick = follow(dt, 0.06);
	for (int s = 0; s < kStrings; ++s) {
		double p = 0;
		for (int b = s * per; b < (s + 1) * per; ++b) p += (pl[size_t(b)] + pr[size_t(b)]) / 2;
		const float v = standing(p, s * per + per / 2, SoundPictures::kBands);
		const float attack = unit((v - lately_[size_t(s)] - 0.03f) * 4.5f);
		lately_[size_t(s)] += slow * (v - lately_[size_t(s)]);
		level_[size_t(s)] += quick * (v - level_[size_t(s)]);
		const float held = ease(0.3f, 0.65f, v) * 0.45f * v;
		const double ring = 1.6 * std::pow(0.25, double(s) / (kStrings - 1));
		auto& a = amp_[size_t(s)];
		a = std::max(a * float(std::exp(-dt / ring)), std::max(attack, held));
	}
}

namespace {
// The spiral of notes: the twelve of an octave round it, C at the top, a turn an octave, the
// lowest inside. In units of the picture's height, from its middle.
QPointF note_place(double note) {
	const double angle = (note + SoundPictures::kLowNote) * M_PI / 6;
	const double radius = 0.075 + 0.335 * note / (SoundPictures::kNotes - 1);
	return {radius * std::sin(angle), -radius * std::cos(angle)};
}
// How strongly two held notes belong together, by the interval between them within an octave.
float consonance(int interval) {
	switch (interval % 12) {
	case 0: return 1.f;               // octaves
	case 7: case 5: return 0.9f;      // fifths and fourths
	case 4: case 8: return 0.75f;     // major thirds and minor sixths
	case 3: case 9: return 0.7f;      // minor thirds and major sixths
	default: return 0.f;              // seconds, sevenths, the tritone: no line
	}
}
}

// Every note heard, against the loudest: a note more than about 35 dB under it is left out, so
// that a chord stays readable over the faint partials around it. A note lights at once and
// fades in a quarter of a second; it counts as held after about a tenth of a second.
void StereoArt::constellation(double dt) {
	const auto& notes = sound_->notes();
	if (int(notes.size()) != SoundPictures::kNotes) return;
	std::array<float, SoundPictures::kNotes> v{};
	float loudest = 0;
	for (int n = 0; n < SoundPictures::kNotes; ++n) {
		if (!(notes[size_t(n)] > 0)) continue;
		const double hz = 440 * std::pow(2.0, (n + SoundPictures::kLowNote - 69) / 12.0);
		const double db = 20 * std::log10(notes[size_t(n)]) + 3 * std::log2(hz / 1000);
		v[size_t(n)] = unit(float((db + 60) / 54));
		loudest = std::max(loudest, v[size_t(n)]);
	}
	// A peak that lies a whole number of times above a lower note heard louder may be that note's
	// overtone and not a note of its own (or a note doubled an octave or a twelfth up: the sound
	// cannot tell). It is shown dimmer, its lines fainter.
	std::array<bool, SoundPictures::kNotes> overtone{};
	constexpr int above[] = {12, 19, 24, 28, 31, 34, 36};   // the 2nd to the 8th harmonic
	for (int n = 0; n < SoundPictures::kNotes; ++n)
		for (int k : above)
			if (n - k >= 0 && v[size_t(n - k)] > 0 && v[size_t(n - k)] >= v[size_t(n)] + 0.04f) overtone[size_t(n)] = true;
	for (int n = 0; n < SoundPictures::kNotes; ++n) {
		float here = v[size_t(n)] < loudest - 0.65f ? 0.f : v[size_t(n)];
		const bool partial = overtone[size_t(n)];
		if (partial) here *= 0.65f;
		auto& g = glow_[size_t(n)];
		g += (here - g) * follow(dt, here > g ? 0.03 : 0.25);
		const float hold = ease(0.2f, 0.5f, here) * (partial ? 0.45f : 1.f);
		auto& h = held_[size_t(n)];
		h += (hold - h) * follow(dt, hold > h ? 0.1 : 0.4);
	}
}

namespace {
// Work in a 540-unit square, with a higher-resolution surface for the fine grooves.
constexpr double label = 85.2;
constexpr QPointF centre{270, 270};

// The surface stays still. Its specular highlights follow the tangent of
// the grooves. Calculate the ridges once per radius, not once per pixel.
QImage pressing() {
	QImage surface(discSize, discSize, QImage::Format_RGB32);
	constexpr double scale = discSize / 540.;
	std::array<float, discSize * 2> ridges;
	for (size_t i = 0; i < ridges.size(); ++i) {
		const double r = i / (4 * scale);
		const double texture = 0.18 * std::sin(r * 4.9) + 0.08 * std::sin(r * 2.4) + 0.06 * std::sin(r * 0.58);
		ridges[i] = float(r < 98 || r > 252 ? 0.52 : 0.83 + texture);
	}
	for (int y = 0; y < discSize; ++y) {
		auto* row = reinterpret_cast<QRgb*>(surface.scanLine(y));
		for (int x = 0; x < discSize; ++x) {
			const double dx = x + 0.5 - discSize / 2, dy = y + 0.5 - discSize / 2;
			const double d = std::sqrt(dx * dx + dy * dy);
			if (d > 255 * scale || d < label * scale) { row[x] = ground; continue; }
			const double a = (0.53 * dx - 0.848 * dy) / d, b = (0.87 * dx + 0.493 * dy) / d;
			const double broad = 1 / (1 + 16 * a * a), narrow = 1 / (1 + 260 * a * a);
			const double shine = 9 + (dx < 0 ? 1 : 0.68) * (37 * broad + 33 * narrow) + 14 / (1 + 30 * b * b);
			const int value = int(shine * ridges[size_t(d * 4)]);
			row[x] = qRgb(4 + value, 5 + value, 8 + int(1.12 * value));
		}
	}
	QPainter p(&surface);
	p.scale(scale, scale);
	p.translate(centre);
	p.setRenderHint(QPainter::Antialiasing);
	const auto ring = [&](double r, double width, QColor tint) {
		p.setPen(QPen(tint, width));
		p.setBrush(Qt::NoBrush);
		p.drawEllipse(QPointF(), r, r);
	};
	ring(255, 2.4, QColor(4, 4, 6));
	ring(254, 0.8, QColor(130, 132, 145, 155));
	ring(252, 1.4, QColor(3, 3, 5));
	for (int r : {91, 94, 98, 134, 171, 210, 249}) {
		ring(r, 1, QColor(0, 0, 0, 140));
		ring(r - 0.75, 0.45, QColor(220, 225, 238, 45));
	}
	// A two-ink paper label, recessed centre and machined spindle.
	ring(label + 1, 3, QColor(3, 3, 6));
	QLinearGradient paperStock(-62, -72, 70, 61);
	paperStock.setColorAt(0, QColor(255, 100, 57));
	paperStock.setColorAt(1, QColor(209, 46, 22));
	p.setPen(Qt::NoPen);
	p.setBrush(paperStock);
	p.drawEllipse(QPointF(), label, label);
	p.setBrush(QColor(246, 232, 199));
	p.drawChord(QRectF(-label, -label, 2 * label, 2 * label), 18 * 16, 144 * 16);
	const QImage logo(":/arietta/branding/logo/arietta-logotype.svg");
	p.setRenderHint(QPainter::SmoothPixmapTransform);
	p.drawImage(QRectF(-47, -58, 94, 14.5), logo);
	ring(label - 3, 0.55, QColor(37, 19, 16, 160));
	ring(34, 0.9, QColor(88, 23, 16, 100));
	ring(33, 0.65, QColor(255, 180, 119, 160));
	p.setPen(QColor(39, 21, 21));
	QFont type;
	type.setBold(true);
	type.setPixelSize(9);
	type.setLetterSpacing(QFont::AbsoluteSpacing, 1.1);
	p.setFont(type);
	p.drawText(QRectF(-79, -7, 42, 14), Qt::AlignCenter, QStringLiteral("33⅓"));
	p.drawText(QRectF(37, -7, 42, 14), Qt::AlignCenter, QStringLiteral("L / R"));
	for (int i = 0; i < 3; ++i) p.fillRect(QRectF(-20 + i * 4, 50 + 4 * i, 40 - 8 * i, 2), QColor(37, 20, 19));
	ring(6.5, 2, QColor(33, 12, 10));
	QRadialGradient hub(-2, -2, 8);
	hub.setColorAt(0, Qt::white);
	hub.setColorAt(0.65, QColor(128, 132, 137));
	hub.setColorAt(1, QColor(28, 29, 34));
	p.setPen(Qt::NoPen);
	p.setBrush(hub);
	p.drawEllipse(QPointF(), 6, 6);
	return surface;
}
}

// A pair of reflections open symmetrically across the grooves. The angle
// depends only on the music. There is no rotating playhead or free-running phase.
void StereoArt::vinyl(double dt) {
	for (int c = 0; c < 2; ++c) {
		const auto& power = sound_->power(c);
		if (power.size() != SoundPictures::kBands) return;
		for (int i = 0; i < grooves; ++i) {
			const float peak = std::max(power[2 * i], power[2 * i + 1]);
			const float target = ease(0.13f, 0.96f, standing(peak, i, grooves));
			auto& v = reflection_[c][i];
			v += follow(dt, target > v ? 0.035 : 0.16) * (target - v);
		}
	}
}

void StereoArt::paintVinyl(QPainter* p) {
	if (plate_.isNull()) plate_ = pressing();
	p->drawImage(QRectF(0, 0, 540, 540), plate_);
	p->translate(centre);
	p->setCompositionMode(QPainter::CompositionMode_Plus);
	for (int c = 0; c < 2; ++c) {
		const Colour base = c ? Colour{0.06f, 0.67f, 1} : Colour{1, 0.21f, 0.04f};
		const Colour high = c ? Colour{0.33f, 1, 0.75f} : Colour{1, 0.74f, 0.18f};
		const int axis = c ? 0 : 180;
		for (int i = 0; i < grooves; ++i) {
			const float u = float(i) / (grooves - 1);
			const float v = reflection_[c][i];
			if (v < 0.01f) continue;
			const double r = 99 + u * 149;
			const QRectF ring(-r, -r, 2 * r, 2 * r);
			const Colour ink = mix(base, high, u);
			const float brightness = v * 0.85f;
			const double half = 1.5 + 72 * v * v;
			const auto arc = [&](double extent, double width, QColor tint) {
				p->setPen(QPen(tint, width, Qt::SolidLine, Qt::RoundCap));
				p->drawArc(ring, qRound((axis - extent) * 16), qRound(extent * 32));
			};
			arc(half + 1, 7, colour(ink, 0.11f * brightness));
			arc(half, 1.15, colour(ink, brightness));
			// Catch the light at both ends, keeping the engraved texture visible.
			p->setPen(Qt::NoPen);
			p->setBrush(colour(mix(ink, paper, 0.65f), v));
			const double a = half * M_PI / 180;
			const double x = (c ? r : -r) * std::cos(a), y = r * std::sin(a);
			for (int sign : {-1, 1}) p->drawEllipse(QPointF(x, sign * y), 1.05, 1.05);
			p->setBrush(Qt::NoBrush);
		}
	}
}

namespace {
// A static scale behind either live display. Fade the edges into the page.
QImage backdrop(bool sky) {
	QImage image(sky ? skySize : stageSize, QImage::Format_RGB32);
	QPainter p(&image);
	const double scale = image.height() / 540.;
	p.scale(scale, scale);
	QRadialGradient background(sky ? 270 : 480, 270, sky ? 270 : 495);
	background.setColorAt(0, sky ? QColor(20, 32, 54) : QColor(13, 23, 31));
	background.setColorAt(0.7, QColor(9, 12, 20));
	background.setColorAt(1, QColor::fromRgb(ground));
	p.fillRect(QRectF(0, 0, sky ? 540 : 960, 540), background);
	return image;
}

QImage stageScale() {
	QImage image = backdrop(false);
	QPainter p(&image);
	p.scale(image.height() / 540., image.height() / 540.);
	p.setRenderHint(QPainter::Antialiasing);
	for (int i = -10; i <= 10; ++i) {
		const double x = 480 + i * 40.32;
		p.setPen(QPen(QColor(193, 214, 233, i == 0 ? 46 : i % 5 == 0 ? 23 : 8), 0.8));
		p.drawLine(QPointF(x, 27), QPointF(x, 513));
		p.setPen(QPen(colour(i < 0 ? leftInk : i > 0 ? rightInk : paper, 0.65f), 1.1));
		const int tick = i % 5 == 0 ? 6 : 2;
		p.drawLine(QPointF(x, 27), QPointF(x, 27 + tick));
		p.drawLine(QPointF(x, 513), QPointF(x, 513 - tick));
	}
	for (int hz : {20, 50, 100, 200, 500, 1000, 2000, 5000, 10000, 20000}) {
		const double y = 513 - 486 * std::log10(hz / 20.) / 3;
		p.setPen(QPen(QColor(148, 183, 210, 26), 0.8));
		p.drawLine(QPointF(76.8, y), QPointF(883.2, y));
		p.setPen(QPen(QColor(156, 169, 180, 130), 1));
		for (double x : {76.8, 480., 883.2}) p.drawLine(QPointF(x - 3, y), QPointF(x + 3, y));
	}
	return image;
}

// A bright point with a soft shoulder. Additive light preserves faint
// neighbouring notes when their halos overlap. A radial gradient filled anew for every point
// cost most of a frame (120 of them in Soundstage: 9 ms at 1080p), so each colour's halo is
// drawn once into a small picture and laid down scaled; its light is linear in the strength,
// which is the painter's opacity.
void glow(QPainter* p, QPointF pos, double radius, Colour ink, float strength) {
	if (!(strength > 0) || !(radius > 0)) return;
	constexpr int side = 96, steps = 32;
	const auto level = [](float v) { return std::clamp(int(std::lround(v * (steps - 1))), 0, steps - 1); };
	const int key = (level(ink.r) * steps + level(ink.g)) * steps + level(ink.b);
	static thread_local std::unordered_map<int, QImage> halos;
	auto found = halos.find(key);
	if (found == halos.end()) {
		if (halos.size() > 512) halos.clear();
		const Colour shade{level(ink.r) / float(steps - 1), level(ink.g) / float(steps - 1), level(ink.b) / float(steps - 1)};
		QImage halo(side, side, QImage::Format_ARGB32_Premultiplied);
		halo.fill(Qt::transparent);
		QPainter h(&halo);
		h.setRenderHint(QPainter::Antialiasing);
		const QPointF middle(side / 2.0, side / 2.0);
		QRadialGradient lens(middle, side / 2.0);
		lens.setColorAt(0, colour(shade, 1));
		lens.setColorAt(0.18, colour(shade, 0.51f));
		lens.setColorAt(0.48, colour(shade, 0.14f));
		lens.setColorAt(1, colour(shade, 0));
		h.setBrush(lens);
		h.setPen(Qt::NoPen);
		h.drawEllipse(middle, side / 2.0, side / 2.0);
		h.end();
		found = halos.emplace(key, std::move(halo)).first;
	}
	const qreal opacity = p->opacity();
	p->setOpacity(opacity * std::min(1.f, strength));
	p->drawImage(QRectF(pos.x() - radius, pos.y() - radius, 2 * radius, 2 * radius), found->second);
	p->setOpacity(opacity);
}
}

void StereoArt::paintStage(QPainter* p) {
	if (plate_.isNull()) plate_ = stageScale();
	p->drawImage(QRectF(0, 0, 960, 540), plate_);
	if (trails_.empty()) return;
	const auto tint = [](float pan) {
		return mix(paper, pan < 0 ? leftInk : rightInk, ease(0, 0.45f, std::abs(pan)));
	};
	p->setCompositionMode(QPainter::CompositionMode_Plus);
	const auto x = [](float pan) { return 480 + 403.2 * pan; };
	for (int b = 0; b < SoundPictures::kBands; ++b) {
		const double y = 513 - 486 * (b + 0.5) / SoundPictures::kBands;
		const Band* last = nullptr;
		for (const auto& frame : trails_) {
			const auto& band = frame.bands[size_t(b)];
			if (last && band.strength > 0.005f && last->strength > 0.005f && std::abs(last->pan - band.pan) > 0.0007f) {
				const float f = float(std::exp((frame.time - at_) / 0.16)) * band.strength;
				p->setPen(QPen(colour(tint(band.pan), f * 1.35f), 1.4, Qt::SolidLine, Qt::FlatCap));
				p->drawLine(QPointF(x(last->pan), y), QPointF(x(band.pan), y));
			}
			last = &band;
		}
		const auto& now = trails_.back().bands[size_t(b)];
		if (now.strength < 0.003f) continue;
		const float v = std::sqrt(now.strength);
		const auto ink = tint(now.pan);
		const QPointF head(x(now.pan), y);
		glow(p, head, 12 + 19 * v, ink, 0.52f * now.strength);
		p->setPen(Qt::NoPen);
		p->setBrush(colour(ink, 0.85f * v));
		p->drawEllipse(head, 1.5 + 4.5 * v, 0.65 + 1.05 * v);
		p->setBrush(colour(paper, v));
		p->drawEllipse(head, 1.3, 0.85);
	}
}

namespace {
QPointF place(int n) { return centre + note_place(n) * 540; }

QImage chart() {
	QImage image = backdrop(true);
	QPainter p(&image);
	p.scale(image.height() / 540., image.height() / 540.);
	p.setRenderHint(QPainter::Antialiasing);
	p.translate(centre);
	// A fixed sky. Keep the background points smaller and darker than any note.
	quint32 seed = 127;
	const auto next = [&] { seed = seed * 1664525u + 1013904223u; return (seed >> 8) / 16777216.; };
	for (int i = 0; i < 1450; ++i) {
		const double x = next() * 540 - 270, y = next() * 540 - 270;
		const double f = std::clamp(1. - (x * x + y * y) / (270. * 270), 0., 1.);
		p.setPen(QPen(QColor(160, 186, 239, int(f * (16 + 74 * next()))), 0.4 + next()));
		p.drawPoint(QPointF(x, y));
	}
	p.setPen(QPen(QColor(113, 149, 203, 100), 0.8));
	p.drawEllipse(QPointF(), 242, 242);
	for (int i = 0; i < 120; ++i) {
		if (i % 10 == 0) {
			p.setPen(QPen(QColor(128, 166, 221, 37), 0.7));
			p.drawLine(QPointF(0, -26), QPointF(0, -230));
		}
		p.setPen(QPen(QColor(174, 193, 224, i % 10 == 0 ? 188 : 84), 1));
		p.drawLine(QPointF(0, -242), QPointF(0, i % 10 == 0 ? -234 : -239));
		p.rotate(3);
	}
	QPainterPath spiral;
	for (int i = 0; i <= 8 * (SoundPictures::kNotes - 1); ++i) {
		const QPointF point = note_place(i / 8.) * 540;
		if (i == 0) spiral.moveTo(point);
		else spiral.lineTo(point);
	}
	p.setPen(QPen(QColor(148, 183, 231, 53), 0.7));
	p.drawPath(spiral);
	p.setPen(Qt::NoPen);
	p.setBrush(QColor(188, 206, 244, 110));
	for (int i = 0; i < SoundPictures::kNotes; ++i) p.drawEllipse(note_place(i) * 540, 1.35, 1.35);
	return image;
}
}

void StereoArt::paintConstellation(QPainter* p) {
	if (plate_.isNull()) plate_ = chart();
	p->drawImage(QRectF(0, 0, 540, 540), plate_);
	p->setCompositionMode(QPainter::CompositionMode_Plus);
	const auto tone = [](int n) {
		return mix(Colour{1, 0.42f, 0.16f}, Colour{0.25f, 0.69f, 1}, ease(16, 51, float(n)));
	};
	// A dense chord joins dozens of pairs, and each line is two strokes, one of them wide: drawn
	// all, they took most of a frame. Only the strongest joins are drawn, and the wide soft stroke
	// only where it would show (its light below one step of 255 is nothing).
	struct Join {
		float strength;
		int a, b;
	};
	std::vector<Join> joins;
	for (int a = 0; a < SoundPictures::kNotes; ++a) {
		if (held_[size_t(a)] < 0.1f) continue;
		for (int b = a + 1; b < std::min(SoundPictures::kNotes, a + 25); ++b) {
			const float s = consonance(b - a) * std::min(held_[size_t(a)], held_[size_t(b)]);
			if (s >= 0.1f) joins.push_back({s, a, b});
		}
	}
	constexpr size_t kMostJoins = 36;
	if (joins.size() > kMostJoins) {
		std::partial_sort(joins.begin(), joins.begin() + kMostJoins, joins.end(), [](const Join& x, const Join& y) { return x.strength > y.strength; });
		joins.resize(kMostJoins);
	}
	for (const Join& j : joins) {
		const float s = j.strength;
		const Colour ink = mix(tone(j.a), tone(j.b), 0.5f);
		if (0.11f * s * s * 255 >= 1) {
			p->setPen(QPen(colour(ink, 0.11f * s * s), 4));
			p->drawLine(place(j.a), place(j.b));
		}
		p->setPen(QPen(colour(mix(ink, paper, 0.32f), 0.86f * s * s), 1.1));
		p->drawLine(place(j.a), place(j.b));
	}
	for (int n = 0; n < SoundPictures::kNotes; ++n) {
		const float g = glow_[size_t(n)];
		if (g < 0.02f) continue;
		const auto at = place(n);
		const auto ink = tone(n);
		glow(p, at, 12 + 44 * g, ink, 0.85f * g);
		glow(p, at, 4 + 8 * g, ink, g);
		const double ray = 19 * g * g;
		p->setPen(QPen(colour(ink, 0.7f * g), 0.9));
		p->drawLine(at - QPointF(ray, 0), at + QPointF(ray, 0));
		p->drawLine(at - QPointF(0, ray), at + QPointF(0, ray));
		p->setPen(Qt::NoPen);
		p->setBrush(colour(paper, g * 1.6f));
		p->drawEllipse(at, 1 + 3 * g, 1 + 3 * g);
	}
}

void StereoArt::paint(QPainter* painter) {
	const bool square = picture_ == Vinyl || picture_ == Constellation;
	if (!stretch_ || picture_ == Resonance || (square && width() != height()))
		painter->fillRect(boundingRect(), QColor::fromRgb(ground));
	if (!stretch_) return;
	painter->save();
	painter->setRenderHint(QPainter::Antialiasing);
	painter->setRenderHint(QPainter::SmoothPixmapTransform);
	if (square) {
		const double side = std::min(width(), height());
		painter->translate((width() - side) / 2, (height() - side) / 2);
		painter->scale(side / 540, side / 540);
		if (picture_ == Constellation) paintConstellation(painter);
		else paintVinyl(painter);
	} else if (picture_ == Resonance) paintStrings(painter);
	else {
		painter->scale(width() / 960, height() / 540);
		paintStage(painter);
	}
	painter->restore();
}

void StereoArt::paintStrings(QPainter* painter) {
	const QRectF r = boundingRect();
	const qreal spacing = r.width() / kStrings;
	painter->setRenderHint(QPainter::Antialiasing);
	for (int s = 0; s < kStrings; ++s) {
		const float t = float(s) / (kStrings - 1);
		const float a = amp_[size_t(s)];
		const Colour tone = mix(signalRed, paper, ease(0.f, 0.75f, t));
		const auto colour = [&](float alpha) {
			return QColor::fromRgbF(std::min(1.f, tone.r), std::min(1.f, tone.g), std::min(1.f, tone.b), std::clamp(alpha, 0.f, 1.f));
		};
		// A harp's shape: the low strings long, the high ones short, all ending on one line.
		const qreal x = r.left() + (s + 0.5) * spacing;
		const qreal bottom = r.top() + r.height() * 0.9, top = r.top() + r.height() * (0.08 + 0.34 * t);
		if (a > 0.004f) {
			// The blur of the string, widest at its middle, in two layers for a soft edge.
			for (const auto& [wide, alpha] : {std::pair{1.0, 0.14 + 0.22 * a}, std::pair{0.45, 0.22 + 0.4 * a}}) {
				QPainterPath lens;
				constexpr int steps = 24;
				const qreal half = spacing * 0.46 * a * wide;
				lens.moveTo(x, top);
				for (int i = 1; i <= steps; ++i) {
					const qreal f = qreal(i) / steps;
					lens.lineTo(x + half * std::sin(M_PI * f), top + (bottom - top) * f);
				}
				for (int i = steps - 1; i >= 0; --i) {
					const qreal f = qreal(i) / steps;
					lens.lineTo(x - half * std::sin(M_PI * f), top + (bottom - top) * f);
				}
				painter->fillPath(lens, colour(float(alpha)));
			}
		}
		// The string itself: faint at rest, bright while it rings.
		painter->setPen(QPen(colour(0.16f + 0.4f * level_[size_t(s)] + 0.6f * a), 1.2));
		painter->drawLine(QPointF(x, top), QPointF(x, bottom));
	}
}
