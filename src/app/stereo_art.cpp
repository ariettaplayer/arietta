// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "stereo_art.h"

#include <QPainter>
#include <QPainterPath>

#include <algorithm>
#include <bit>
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
float standing(double power, int band, int bands, double top = 20000) {
	const double hz = 20 * std::pow(top / 20, (band + 0.5) / bands);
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
	plate_ = canvas_ = {};
	engraving_.reset();
	for (auto& side : light_) side = {};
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
	haze_.clear();
	stood_ = 0;
	coming_ = -1;
	if (chord_ >= 0) {
		chord_ = -1;
		emit chordChanged();
	}
	for (auto& side : reflection_) side.fill(0);
	pan_.fill(0);
	seen_.fill(0);
	amp_.fill(0);
	free_.fill(0);
	over_.fill(0);
	level_.fill(0);
	lately_.fill(0);
	stroke_.fill(0);
	pinch_.fill(0);
	drawn_ = {};
	wash_ = 0;
	glow_.fill(0);
	held_.fill(0);
}

void StereoArt::capture() {
	if (!sound_) return;
	if (sound_->silent()) {
		if (stretch_) {
			stretch_ = 0;
			clear();
			if (picture_ == Vinyl) canvas_ = {};
			show();
		}
		return;
	}
	const double now = sound_->position();
	const bool reset = stretch_ != sound_->stretch() || now < at_ || now - at_ > 0.5;
	if (!reset && now <= at_) return;   // paused: the picture stands
	const auto drawn = drawn_;
	if (reset) clear(), drawn_ = drawn;              // (what is on the screen, whatever came before)
	const double dt = reset ? 1.0 / 60 : now - at_;
	at_ = now;
	stretch_ = sound_->stretch();
	switch (picture_) {
	case Soundstage: soundstage(dt); break;
	case Resonance: resonance(dt); break;
	case Constellation: constellation(dt); break;
	case Vinyl: vinyl(dt); break;
	}
	show();
}

// (Not painted where the graphics card draws it, light_view.h, and nobody sees this one.)
void StereoArt::show() {
	if (isVisible()) update();
}

void StereoArt::itemChange(ItemChange change, const ItemChangeData& value) {
	if (change == ItemVisibleHasChanged && value.boolValue) update();
	QQuickPaintedItem::itemChange(change, value);
}

// Each band at its balance, (R - L) / (R + L) of its power across. Only bands that stand out
// of the floor move their place: a weak one fades where it was before its balance (two kinds of
// noise) can wander. The light fades in a thirteenth of a second, which leaves a short trail.
void StereoArt::soundstage(double dt) {
	const auto& pl = sound_->highPower(0);
	const auto& pr = sound_->highPower(1);
	if (int(pl.size()) != SoundPictures::kBands) return;
	if (top_ != sound_->top()) top_ = sound_->top(), clear(), plate_ = {};      // (each band is another one, and the scale too)
	// Store observations, not a screen-sized decay buffer. Limit both the
	// time window and the point count on high refresh rate displays.
	trails_.push_back({at_, {}});
	while (at_ - trails_.front().time > 0.24 || trails_.size() > 64) trails_.pop_front();
	const float move = follow(dt, 0.05);
	for (int b = 0; b < SoundPictures::kBands; ++b) {
		const double l = pl[size_t(b)], r = pr[size_t(b)];
		const float v = standing((l + r) / 2, b, SoundPictures::kBands, top_);
		const float sure = ease(0.28f, 0.5f, v);
		// A band seen anew stands where it is heard at once; one seen before moves there.
		if (l + r > 1e-14) pan_[size_t(b)] += (seen_[size_t(b)] < 0.05f ? sure : move * sure) * (float((r - l) / (r + l)) - pan_[size_t(b)]);
		seen_[size_t(b)] += (sure - seen_[size_t(b)]) * follow(dt, sure > seen_[size_t(b)] ? 0.03 : 0.12);
		const float bright = seen_[size_t(b)] * v * v;
		trails_.back().bands[size_t(b)] = {pan_[size_t(b)], bright};
	}
	// The bodies: soft light round each place, as wide as it is in stereo and no wider for being loud, one going over
	// into the next, dying away in a third of a second, and never beyond the two channels.
	if (haze_.empty()) haze_.assign(size_t(hazeWide * hazeHigh * 3), 0.f);
	const float keep = float(std::exp(-dt / 0.26));
	static const std::array<float, 264> shape = [] {       // a bright middle in a soft shoulder, a hundred steps to its width
		std::array<float, 264> t;
		for (size_t i = 0; i < t.size(); ++i) t[i] = float(0.62 * std::exp(-double(i * i) / 1e4) + 0.38 * std::exp(-9 * double(i * i) / 1e4));
		return t;
	}();
	// Each band with a little of its neighbours, by how strong they are: a voice is one body, not a comb.
	std::array<Band, SoundPictures::kBands> body;
	std::array<float, SoundPictures::kBands> wide_as;
	for (int b = 0; b < SoundPictures::kBands; ++b) {
		static constexpr float part[] = {0.45f, 0.75f, 0.94f, 1.f, 0.94f, 0.75f, 0.45f};
		float most = 0, all = 1e-6f, pan = 0, spread = 0;
		for (int k = -3; k <= 3; ++k) {
			const int n = std::clamp(b + k, 0, SoundPictures::kBands - 1);
			const Band& here = trails_.back().bands[size_t(n)];
			const float w = part[k + 3] * here.strength;
			most = std::max(most, w), all += w * w, pan += w * w * here.pan, spread += w * w * sound_->apart()[size_t(n)];
		}
		body[size_t(b)] = {pan / all, most};
		wide_as[size_t(b)] = spread / all;
	}
	for (float& v : haze_) v *= keep;
	static const std::array<float, hazeWide> inside = [] {
		std::array<float, hazeWide> t;
		for (int x = 0; x < hazeWide; ++x) t[size_t(x)] = 1 - ease(0.86f, 1.06f, std::abs((x + 0.5f) / hazeWide - 0.5f) * 960 / 403.2f);
		return t;
	}();
	for (int y = 0; y < hazeHigh; ++y) {
		// (The scale runs from 513 down to 27 of 540.)
		const float at = (513 - (y + 0.5f) * 540 / hazeHigh) / 486 * SoundPictures::kBands - 0.5f;
		if (at < -1 || at > SoundPictures::kBands) continue;
		const int low = std::clamp(int(std::floor(at)), 0, SoundPictures::kBands - 2);
		const float part = unit(at - low), here = ease(-1, 0, at) * (1 - ease(SoundPictures::kBands - 1, SoundPictures::kBands, at));
		const Band &a = body[size_t(low)], &b = body[size_t(low + 1)];
		const float sum = a.strength * (1 - part) + b.strength * part + 1e-6f;
		// Its place by what is louder of the two, so that silence beside a sound does not draw it away.
		const float pan = (a.pan * a.strength * (1 - part) + b.pan * b.strength * part) / sum, light = sum * here;
		if (light < 0.004f) continue;
		const float wide = 9 + 42 * (wide_as[size_t(low)] * (1 - part) + wide_as[size_t(low + 1)] * part);
		const float middle = (480 + 403.2f * pan) / 960 * hazeWide - 0.5f;
		const Colour ink = mix(paper, pan < 0 ? leftInk : rightInk, ease(0, 0.45f, std::abs(pan))) * (0.55f * std::sqrt(light));
		float* const row = haze_.data() + size_t(y * hazeWide * 3);
		const float step = 100 / wide;
		for (int x = std::max(0, int(middle - 2.6f * wide)); x <= std::min(hazeWide - 1, int(middle + 2.6f * wide)); ++x) {
			const float f = shape[std::min(shape.size() - 1, size_t(std::abs(x - middle) * step))] * inside[size_t(x)];
			float* const to = row + 3 * x;
			to[0] = std::max(to[0], ink.r * f);
			to[1] = std::max(to[1], ink.g * f);
			to[2] = std::max(to[2], ink.b * f);
		}
	}
}

// A string for every two bands. An attack (the band rising over what it has been lately) sets it
// ringing at once; a held note keeps it at a little of that; after the note it dies away, a low
// string in a second and a half, a high one in under half a second, so a chord fades unevenly.
// All that goes for as far as the band stands out of those round it: what all of them have (a drum) is no
// string's own, and leaves each a faint body only.
// Nothing here moves at the string's own frequency: the picture is the blur a string makes.
void StereoArt::resonance(double dt) {
	const auto& pl = sound_->power(0);
	const auto& pr = sound_->power(1);
	if (int(pl.size()) != SoundPictures::kBands) return;
	constexpr int per = SoundPictures::kBands / kStrings;
	const float slow = follow(dt, 0.35), quick = follow(dt, 0.06);
	std::array<float, kStrings> loud, clear;
	for (int s = 0; s < kStrings; ++s) {
		double p = 0;
		for (int b = s * per; b < (s + 1) * per; ++b) p += (pl[size_t(b)] + pr[size_t(b)]) / 2;
		loud[size_t(s)] = standing(p, s * per + per / 2, SoundPictures::kBands);
	}
	for (int s = 0; s < kStrings; ++s) {
		// What lies round it, an octave each way (less than half of that is more: other notes of a chord), and which is the top
		// of a note that reaches over two or three.
		std::array<float, 14> round;
		size_t n = 0;
		float beside = 0;
		for (int k = std::max(0, s - 7); k <= std::min(kStrings - 1, s + 7); ++k)
			if (std::abs(k - s) > 1) round[n++] = loud[size_t(k)];
			else if (k != s) beside = std::max(beside, loud[size_t(k)]);
		const auto usual = round.begin() + ptrdiff_t(n * 2 / 5);
		std::nth_element(round.begin(), usual, round.begin() + ptrdiff_t(n));
		clear[size_t(s)] = ease(0.07f, 0.24f, loud[size_t(s)] - *usual) * ease(-0.10f, -0.02f, loud[size_t(s)] - beside);
	}
	for (int s = 0; s < kStrings; ++s) {
		const float v = loud[size_t(s)], own = clear[size_t(s)];
		// (Whose stroke it was shows a tenth of a second later, when enough of the note was heard: so long it is remembered.)
		float& stroke = stroke_[size_t(s)];
		stroke = std::max(stroke * float(std::exp(-dt / 0.3)), unit((v - lately_[size_t(s)] - 0.03f) * 4.5f));
		const float attack = std::max(0.2f * unit((v - lately_[size_t(s)] - 0.03f) * 4.5f), unit(1.4f * stroke * own));
		lately_[size_t(s)] += slow * (v - lately_[size_t(s)]);
		level_[size_t(s)] += quick * (v - level_[size_t(s)]);
		const float held = ease(0.3f, 0.65f, v) * v * (0.14f + 0.62f * own);
		// (A note just begun is spread over its neighbours until enough of it was heard: they do not ring on beside it.)
		float other = 0;
		for (int k = std::max(0, s - 3); k <= std::min(kStrings - 1, s + 3); ++k) other = std::max(other, clear[size_t(k)] * ease(0.08f, 0.2f, loud[size_t(k)] - v));
		const double ring = 1 / (1 / (1.6 * std::pow(0.25, double(s) / (kStrings - 1))) + 12 * other);
		auto& a = free_[size_t(s)];
		auto& pinch = pinch_[size_t(s)];
		pinch *= float(std::exp(-dt / 0.08));
		if (attack > 0.5f && attack > a + 0.2f) pinch = 1;
		a = std::max(a * float(std::exp(-dt / ring)), std::max(attack, held));
	}
	// What a string lights is what is round it as well. (As paintStrings has it.)
	const auto lights = [this](const std::array<float, kStrings>& rings) -> const std::vector<float>& {
		for (int s = 0; s < kStrings; ++s) {
			float round = 0;
			for (int k = std::max(0, s - 3); k <= std::min(kStrings - 1, s + 3); ++k) {
				const float a = rings[size_t(k)], off = float(k - s) / (1 + 2.2f * a), f = std::max(0.f, 1 - off * off);
				round += a * a * f * f;
			}
			const float a = rings[size_t(s)];
			strings_light_[size_t(s)] = std::pow(std::min(1.f, 0.07f + 0.09f * round + 0.35f * a * a), 2.2f);
		}
		return strings_light_;
	};
	// Struck and silent again too often, they go on ringing in between.
	// (By what they would do, and by what they do: let go of, they fall later than they would have.)
	auto next = free_;
	for (size_t s = 0; s < next.size(); ++s) next[s] = std::max(next[s], over_[s] * float(std::exp(-dt / 0.25)));
	if (!sound_->calm()) {
		amp_ = free_, over_.fill(0), drawn_ = {amp_, level_, pinch_};
		return;
	}
	const double now = sound_->clock();
	const bool often = strings_limit_.holds(now, lights(free_));
	const bool hold = shown_limit_.holds(now, lights(next)) || often;
	for (int s = 0; s < kStrings; ++s) {
		// (What is shown is what rings by itself, to the last bit, wherever nothing is held above it.)
		float &a = amp_[size_t(s)], &over = over_[size_t(s)];
		const float from = free_[size_t(s)];
		over = (hold ? a : over) * float(std::exp(-dt / (hold ? 6 : 0.25)));
		if (over < from + 0.002f) over = 0;
		a = std::max(from, over);
	}
	see_strings();
	strings_gate_.shape(width() > 0 ? std::clamp(height() / width(), 0.2, 2.) : 9 / 16.);
	if (strings_gate_.lets(now, strings_seen_)) drawn_ = {amp_, level_, pinch_};
	else amp_ = drawn_[0];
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
	// A name comes when the same chord has stood for a third of a second, and goes half a second after it.
	const int now = chord_of();
	if (now != coming_) coming_ = now, stood_ = 0;
	else stood_ += dt;
	if (coming_ != chord_ && stood_ > (coming_ >= 0 ? 0.33 : 0.5)) {
		chord_ = coming_;
		emit chordChanged();
	}
	// The chord's shape fills with a little light of its kind: warm for major, cool for minor.
	static constexpr std::array<float, 3> tints[] = {{1, 0.60f, 0.28f}, {0.40f, 0.44f, 1}, {1, 0.46f, 0.38f}, {1, 0.74f, 0.46f}, {0.34f, 0.62f, 1}, {0.70f, 0.78f, 0.80f}};
	if (chord_ >= 0) {
		root_ = chord_ / 8;
		const auto& to = tints[size_t(chord_ % 8)];
		for (size_t i = 0; i < 3; ++i) tint_[i] = wash_ < 0.02f ? to[i] : tint_[i] + (to[i] - tint_[i]) * follow(dt, 0.2);
	}
	wash_ += ((chord_ >= 0 ? 1.f : 0.f) - wash_) * follow(dt, 0.25);
}

// Only what is plain: the notes held are a chord's own, every one of them, and no other. Which of
// two with the same notes (A minor seventh, C sixth) the lowest note says.
int StereoArt::chord_of() const {
	int notes = 0, lowest = -1;
	for (int n = 0; n < SoundPictures::kNotes; ++n) {
		if (held_[size_t(n)] < 0.5f) continue;                // (what may be an overtone is held at 0.45 at the most)
		notes |= 1 << ((n + SoundPictures::kLowNote) % 12);
		if (lowest < 0) lowest = (n + SoundPictures::kLowNote) % 12;
	}
	if (std::popcount(unsigned(notes)) < 3) return -1;
	static constexpr std::pair<int, Chord> kinds[] = {
		{0b000010010001, Major}, {0b000010001001, Minor}, {0b010010010001, Seventh}, {0b100010010001, MajorSeventh}, {0b010010001001, MinorSeventh}, {0b000001001001, Diminished}};
	int found = -1;
	for (int root = 0; root < 12; ++root) {
		const int seen = ((notes >> root) | (notes << (12 - root))) & 0xfff;
		for (const auto& [shape, kind] : kinds)
			if (seen == shape && (found < 0 || root == lowest)) found = root * 8 + kind;
	}
	return found;
}

namespace {
// Work in a 540-unit square, with a higher-resolution surface for the fine grooves.
constexpr double label = 85.2;
constexpr QPointF centre{270, 270};

// The surface stays still: a picture of a record (tools/scene_parts.py), with Arietta's label on it.
QImage pressing() {
	QImage surface(discSize, discSize, QImage::Format_RGB32);
	constexpr double scale = discSize / 540.;
	QPainter p(&surface);
	p.setRenderHint(QPainter::SmoothPixmapTransform);
	p.drawImage(QRectF(0, 0, discSize, discSize), QImage(QStringLiteral(":/arietta/scenes/record.jpg")));
	p.scale(scale, scale);
	p.translate(centre);
	p.setRenderHint(QPainter::Antialiasing);
	const auto ring = [&](double r, double width, QColor tint) {
		p.setPen(QPen(tint, width));
		p.setBrush(Qt::NoBrush);
		p.drawEllipse(QPointF(), r, r);
	};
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
	// (On a screen that stands upright the record is as wide as that, and its light a large part of what one sees at once.)
	engrave(next_);
	if (!sound_->calm()) {
		std::swap(canvas_, next_);
		return;
	}
	static const auto linear = [] {
		std::array<float, 256> of;
		for (int i = 0; i < 256; ++i) of[size_t(i)] = i <= 10 ? float(i) / 255 / 12.92f : std::pow((float(i) / 255 + 0.055f) / 1.055f, 2.4f);
		return of;
	}();
	constexpr int part = discSize / kPlaces;
	for (int y = 0; y < kPlaces; ++y)
		for (int x = 0; x < kPlaces; ++x) {
			float sum = 0;
			for (int j = 0; j < 4; ++j) {
				const QRgb* const row = reinterpret_cast<const QRgb*>(next_.constScanLine(y * part + 2 + 5 * j)) + x * part;
				for (int i = 0; i < 4; ++i) {
					const QRgb c = row[(5 * i + 2 * j + 2) % part];
					sum += 0.2126f * linear[size_t(qRed(c))] + 0.7152f * linear[size_t(qGreen(c))] + 0.0722f * linear[size_t(qBlue(c))];
				}
			}
			record_seen_[size_t(y * kPlaces + x)] = sum / 16;
		}
	const double wide = std::max(1., sound_->screen().width()) / std::max(1., width());
	record_gate_.field(wide / 3, wide / 4);
	if (record_gate_.lets(sound_->clock(), record_seen_)) std::swap(canvas_, next_);
}

namespace {
// Where a channel's part lies in the four bytes of a pixel of Format_RGB32.
constexpr bool little = std::endian::native == std::endian::little;
constexpr int blue = little ? 0 : 3, green = little ? 1 : 2, red = little ? 2 : 1;
constexpr double discScale = discSize / 540.;
constexpr int quarter = discSize / 2;
constexpr int perDegree = 8, widest = 78 * perDegree;       // the angles a reflection can open to
double groove_radius(int i, int count) { return 99 + 149. * i / (count - 1); }
}

// Which pixels each groove lights, and how much, worked out once: for a quarter of the record (the
// others are its mirror images), in the order of their angle from the middle of the reflection. A
// reflection that is open so far is then the beginning of its groove's list, and nothing has to be
// drawn as a shape: that took six times as long.
struct Engraving {
	struct Spot { uint32_t at; uint16_t cover; };
	struct Groove { std::vector<Spot> spots; std::array<uint32_t, widest + 1> upto; };
	std::vector<Groove> grooves;
	explicit Engraving(int count) : grooves(size_t(count)) {
		struct Found { uint32_t at; uint16_t cover, angle; };
		std::vector<std::vector<Found>> found{size_t(count)};
		const double apart = 149. / (count - 1), reach = 3.5 + 0.5 / discScale;
		for (int y = 0; y < quarter; ++y) {
			for (int x = 0; x < quarter; ++x) {
				const double dx = (x + 0.5) / discScale, dy = (y + 0.5) / discScale, r = std::hypot(dx, dy);
				if (r < 99 - reach || r > 248 + reach) continue;
				const int angle = int(std::atan2(dy, dx) * 180 / M_PI * perDegree);
				if (angle >= widest) continue;
				for (int i = std::max(0, int((r - 99 - reach) / apart)); i <= std::min(count - 1, int((r - 99 + reach) / apart) + 1); ++i) {
					const double off = std::abs(r - groove_radius(i, count));
					const auto covered = [&](double width) { return std::clamp((width / 2 - off) * discScale + 0.5, 0., 1.); };
					const double cover = covered(1.15) + 0.11 * covered(7);        // the line, and its light around it
					if (cover > 0.002) found[size_t(i)].push_back({uint32_t(4 * (y * quarter + x)), uint16_t(std::lround(cover * 256)), uint16_t(angle)});
				}
			}
		}
		for (int i = 0; i < count; ++i) {
			auto& list = found[size_t(i)];
			std::stable_sort(list.begin(), list.end(), [](const Found& a, const Found& b) { return a.angle < b.angle; });
			Groove& g = grooves[size_t(i)];
			g.spots.reserve(list.size());
			size_t n = 0;
			for (int angle = 0; angle <= widest; ++angle) {
				while (n < list.size() && list[n].angle < angle) g.spots.push_back({list[n].at, list[n].cover}), ++n;
				g.upto[size_t(angle)] = uint32_t(n);
			}
		}
	}
};

void StereoArt::engrave(QImage& on) {
	if (plate_.isNull()) plate_ = pressing();
	if (!engraving_) engraving_ = std::make_shared<const Engraving>(grooves);
	if (on.isNull()) on = QImage(discSize, discSize, QImage::Format_RGB32);
	// The light of each side, 64 for a step of the screen's.
	for (int c = 0; c < 2; ++c) {
		light_[c].assign(size_t(4 * quarter * quarter), 0);
		uint16_t* light = light_[c].data();
		const Colour base = c ? Colour{0.06f, 0.67f, 1} : Colour{1, 0.21f, 0.04f};
		const Colour high = c ? Colour{0.33f, 1, 0.75f} : Colour{1, 0.74f, 0.18f};
		for (int i = 0; i < grooves; ++i) {
			const float v = reflection_[c][i];
			if (v < 0.01f) continue;
			const Colour ink = mix(base, high, float(i) / (grooves - 1)) * (v * 0.85f * 255 * 64 / 256);
			const uint32_t r = uint32_t(ink.r), g = uint32_t(ink.g), b = uint32_t(ink.b);
			const Engraving::Groove& groove = engraving_->grooves[size_t(i)];
			const Engraving::Spot* spots = groove.spots.data();
			const auto shine = [&](uint32_t from, uint32_t to, uint32_t part) {
				const uint32_t pr = r * part / 8, pg = g * part / 8, pb = b * part / 8;
				for (uint32_t k = from; k < to; ++k) {
					uint16_t* at = light + spots[k].at;
					at[red] = uint16_t(at[red] + pr * spots[k].cover);
					at[green] = uint16_t(at[green] + pg * spots[k].cover);
					at[blue] = uint16_t(at[blue] + pb * spots[k].cover);
				}
			};
			// Its end is soft, over a degree.
			const int open = std::min(widest - perDegree, int((1.5 + 72 * v * v) * perDegree));
			shine(0, groove.upto[size_t(open)], 8);
			for (int k = 0; k < perDegree; ++k) shine(groove.upto[size_t(open + k)], groove.upto[size_t(open + k + 1)], uint32_t(perDegree - 1 - k));
		}
	}
	const int stride = int(on.bytesPerLine());
	uchar* const top = on.bits();
	const uchar* const plate = plate_.constBits();
	for (int y = 0; y < quarter; ++y) {
		const uint16_t* const left = light_[0].data() + 4 * y * quarter;
		const uint16_t* const right = light_[1].data() + 4 * y * quarter;
		for (int row : {quarter - 1 - y, quarter + y}) {
			uchar* to = top + row * stride;
			const uchar* from = plate + row * plate_.bytesPerLine();
			for (int x = 0; x < quarter; ++x)
				for (int k = 0; k < 4; ++k) to[4 * x + k] = uchar(std::min(255, from[4 * x + k] + (left[4 * (quarter - 1 - x) + k] >> 6)));
			to += 4 * quarter;
			from += 4 * quarter;
			for (int k = 0; k < 4 * quarter; ++k) to[k] = uchar(std::min(255, from[k] + (right[k] >> 6)));
		}
	}
	// Catch the light at both ends, keeping the engraved texture visible.
	for (int c = 0; c < 2; ++c) {
		const Colour base = c ? Colour{0.06f, 0.67f, 1} : Colour{1, 0.21f, 0.04f};
		const Colour high = c ? Colour{0.33f, 1, 0.75f} : Colour{1, 0.74f, 0.18f};
		for (int i = 0; i < grooves; ++i) {
			const float v = reflection_[c][i];
			if (v < 0.01f) continue;
			const Colour ink = mix(mix(base, high, float(i) / (grooves - 1)), paper, 0.65f) * (v * 255);
			const double r = groove_radius(i, grooves), a = (1.5 + 72 * v * v) * M_PI / 180;
			for (int sign : {-1, 1}) {
				const double cx = (centre.x() + (c ? r : -r) * std::cos(a)) * discScale, cy = (centre.y() + sign * r * std::sin(a)) * discScale;
				for (int y = int(cy) - 2; y <= int(cy) + 2; ++y) {
					uchar* to = top + y * stride;
					for (int x = int(cx) - 2; x <= int(cx) + 2; ++x) {
						const float cover = unit(float(1.05 * discScale + 0.5 - std::hypot(x + 0.5 - cx, y + 0.5 - cy)));
						if (cover <= 0) continue;
						const auto add = [&](int k, float light) { to[4 * x + k] = uchar(std::min(255, to[4 * x + k] + int(light * cover))); };
						add(red, ink.r);
						add(green, ink.g);
						add(blue, ink.b);
					}
				}
			}
		}
	}
}

void StereoArt::paintVinyl(QPainter* p) {
	if (canvas_.isNull()) engrave(canvas_);
	p->drawImage(QRectF(0, 0, 540, 540), canvas_);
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

QImage stageScale(double top) {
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
	for (int hz : {20, 50, 100, 200, 500, 1000, 2000, 5000, 10000, 20000, 30000, 40000}) {
		if (hz > top) break;
		const double y = 513 - 486 * std::log(hz / 20.) / std::log(top / 20);
		p.setPen(QPen(QColor(148, 183, 210, hz == 20000 ? 60 : 26), 0.8));       // (a little clearer where hearing ends)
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

void StereoArt::light(QImage& to) const {
	constexpr int times = stageSize.width() / hazeWide, wide = stageSize.width();
	static_assert(times == 4 && times * hazeWide == wide && times * hazeHigh == stageSize.height());
	// Two rows of the light as wide as the picture, four bytes a pixel as the picture has them, in 1/32 of
	// a step of 255. What is done for every pixel is plain sums over whole rows, eight and more at a time.
	using Row = std::array<uint16_t, size_t(wide * 4)>;
	static thread_local std::array<Row, 2> rows;
	const auto fill = [&](Row& row, int y) {
		std::array<std::array<int, 4>, hazeWide + 2> cells{};               // one more at each side
		int most = 0;
		if (!haze_.empty()) {
			const float* const from = haze_.data() + size_t(std::clamp(y, 0, hazeHigh - 1) * hazeWide * 3);
			for (int x = 0; x < hazeWide; ++x)
				for (int c = 0; c < 3; ++c) {
					const int v = int(unit(from[3 * x + c]) * 255 * 32);
					cells[size_t(x + 1)][size_t(QSysInfo::ByteOrder == QSysInfo::LittleEndian ? 2 - c : 1 + c)] = v;
					most = std::max(most, v);
				}
			cells.front() = cells[1], cells.back() = cells[hazeWide];
		}
		if (most < 32) return false;
		uint16_t* out = row.data();
		for (int x = 0; x < hazeWide; ++x)
			for (int k = 0; k < times; ++k, out += 4) {
				// (The middle of a cell lies between its second and third pixel.)
				const auto &a = cells[size_t(x + (k < 2 ? 0 : 1))], &b = cells[size_t(x + (k < 2 ? 1 : 2))];
				const int part = k < 2 ? 5 + 2 * k : 2 * k - 3;
				for (size_t c = 0; c < 4; ++c) out[c] = uint16_t((a[c] * (8 - part) + b[c] * part) / 8);
			}
		return true;
	};
	int upper = 0;
	std::array<bool, 2> any{fill(rows[0], 0), false};
	any[1] = any[0];
	rows[1] = rows[0];
	for (int cell = -1; cell < hazeHigh; ++cell) {
		if (cell >= 0) {
			upper = 1 - upper;
			any[size_t(1 - upper)] = fill(rows[size_t(1 - upper)], cell + 1);
		}
		const uint16_t *a = rows[size_t(upper)].data(), *b = rows[size_t(1 - upper)].data();
		const bool above = any[size_t(upper)], below = any[size_t(1 - upper)];
		for (int k = 0; k < times; ++k) {
			const int y = cell * times + times / 2 + k;
			if (y < 0 || y >= to.height()) continue;
			const uchar* const plate = plate_.constScanLine(y);
			uchar* const out = to.scanLine(y);
			const unsigned down = below ? unsigned(2 * k + 1) : 0, up = above ? unsigned(7 - 2 * k) : 0;
			if (!down && !up) std::copy_n(plate, wide * 4, out);
			else
				for (int x = 0; x < wide * 4; ++x) {
					const unsigned v = plate[x] + uint16_t(uint16_t(a[x] * up + b[x] * down) >> 8);
					out[x] = uchar(v > 255 ? 255 : v);
				}
		}
	}
}

void StereoArt::paintStage(QPainter* p) {
	if (plate_.isNull()) plate_ = stageScale(top_);
	// The scale with the light on it, brought to its size here: the painter's own way of enlarging took
	// longer than all the rest.
	if (canvas_.isNull()) canvas_ = QImage(stageSize, QImage::Format_RGB32);
	light(canvas_);
	p->drawImage(QRectF(0, 0, 960, 540), canvas_);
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
				const float f = float(std::exp((frame.time - at_) / 0.075)) * band.strength;
				p->setPen(QPen(colour(tint(band.pan), f * 0.6f), 1.2, Qt::SolidLine, Qt::FlatCap));
				p->drawLine(QPointF(x(last->pan), y), QPointF(x(band.pan), y));
			}
			last = &band;
		}
		const auto& now = trails_.back().bands[size_t(b)];
		if (now.strength < 0.003f) continue;
		const float v = std::sqrt(now.strength);
		const auto ink = tint(now.pan);
		const QPointF head(x(now.pan), y);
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
	p.setPen(QPen(QColor(150, 166, 200, 150), 1));
	p.drawEllipse(QPointF(), 242, 242);
	p.setPen(QPen(QColor(150, 166, 200, 70), 0.8));
	p.drawEllipse(QPointF(), 229, 229);
	p.setPen(QPen(QColor(150, 166, 200, 26), 0.7));
	for (int octave = 1; octave <= 6; ++octave) {               // the Cs' distances, one circle an octave
		const double r = std::hypot(note_place(12 * octave + 24 - SoundPictures::kLowNote).x(), note_place(12 * octave + 24 - SoundPictures::kLowNote).y()) * 540;
		if (r < 222) p.drawEllipse(QPointF(), r, r);
	}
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
	p.setPen(QPen(QColor(168, 184, 220, 84), 1.3));
	p.drawPath(spiral);
	p.setPen(Qt::NoPen);
	p.setBrush(QColor(188, 206, 244, 110));
	for (int i = 0; i < SoundPictures::kNotes; ++i) p.drawEllipse(note_place(i) * 540, 1.35, 1.35);
	return image;
}
}

QPointF StereoArt::place_of(double note) { return note_place(note); }

StereoArt::Shape StereoArt::shape() const {
	Shape is;
	is.wash = wash_, is.tint = tint_;
	// A dense chord joins dozens of pairs: drawn all, they took most of a frame. Only the strongest are.
	for (int a = 0; a < SoundPictures::kNotes; ++a) {
		if (held_[size_t(a)] < 0.1f) continue;
		for (int b = a + 1; b < std::min(SoundPictures::kNotes, a + 25); ++b) {
			const float s = consonance(b - a) * std::min(held_[size_t(a)], held_[size_t(b)]);
			if (s >= 0.1f) is.joins.push_back({s, a, b});
		}
	}
	if (is.joins.size() > kMostJoins) {
		std::partial_sort(is.joins.begin(), is.joins.begin() + kMostJoins, is.joins.end(), [](const Shape::Join& x, const Shape::Join& y) { return x.strength > y.strength; });
		is.joins.resize(kMostJoins);
	}
	if (wash_ <= 0.02f) return is;
	std::vector<QPointF> points;
	for (int n = 0; n < SoundPictures::kNotes; ++n) {
		if (held_[size_t(n)] < 0.25f) continue;
		points.push_back(note_place(n));
		if (is.root < 0 && (n + SoundPictures::kLowNote) % 12 == root_) is.root = n;
	}
	std::sort(points.begin(), points.end(), [](QPointF a, QPointF b) { return a.x() != b.x() ? a.x() < b.x() : a.y() < b.y(); });
	std::vector<QPointF>& hull = is.outline;
	for (int pass = 0; pass < 2; ++pass) {
		const auto from = hull.size();
		for (const QPointF& at : points) {
			while (hull.size() >= from + 2) {
				const QPointF a = hull[hull.size() - 2], b = hull.back();
				if ((b.x() - a.x()) * (at.y() - a.y()) - (b.y() - a.y()) * (at.x() - a.x()) > 0) break;
				hull.pop_back();
			}
			hull.push_back(at);
		}
		if (!hull.empty()) hull.pop_back();
		std::reverse(points.begin(), points.end());
	}
	return is;
}

void StereoArt::paintConstellation(QPainter* p) {
	if (plate_.isNull()) plate_ = chart();
	p->drawImage(QRectF(0, 0, 540, 540), plate_);
	p->setCompositionMode(QPainter::CompositionMode_Plus);
	const auto tone = [](int n) {
		return mix(Colour{1, 0.42f, 0.16f}, Colour{0.25f, 0.69f, 1}, ease(16, 51, float(n)));
	};
	const Shape all = shape();
	if (all.outline.size() >= 3) {
		const Colour ink{tint_[0], tint_[1], tint_[2]};
		QPolygonF hull;
		QPointF middle;
		for (const QPointF& at : all.outline) hull << centre + at * 540, middle += hull.back() / double(all.outline.size());
		double reach = 1;
		for (const QPointF& at : hull) reach = std::max(reach, std::hypot(at.x() - middle.x(), at.y() - middle.y()));
		QRadialGradient fill(middle, reach);
		fill.setColorAt(0, colour(ink, 0.09f * wash_));
		fill.setColorAt(1, colour(ink, 0.23f * wash_));
		p->setPen(QPen(colour(mix(ink, paper, 0.4f), 0.35f * wash_), 1));
		p->setBrush(fill);
		p->drawPolygon(hull);
	}
	if (all.root >= 0) {
		p->setBrush(Qt::NoBrush);
		p->setPen(QPen(colour(mix(tone(all.root), paper, 0.35f), 0.85f * wash_), 1.4));
		p->drawEllipse(place(all.root), 19, 19);
	}
	// (Each line is two strokes, one of them wide, and that one is drawn only where it would show: its light below one step of
	// 255 is nothing.)
	for (const Shape::Join& j : all.joins) {
		const float s = j.strength;
		const Colour ink = mix(tone(j.a), tone(j.b), 0.5f);
		if (0.16f * s * s * 255 >= 1) {
			p->setPen(QPen(colour(ink, 0.16f * s * s), 6));
			p->drawLine(place(j.a), place(j.b));
		}
		p->setPen(QPen(colour(mix(ink, paper, 0.32f), 0.95f * s * s), 1.7));
		p->drawLine(place(j.a), place(j.b));
	}
	for (int n = 0; n < SoundPictures::kNotes; ++n) {
		const float g = glow_[size_t(n)];
		if (g < 0.02f) continue;
		const auto at = place(n);
		const auto ink = tone(n);
		glow(p, at, 18 + 62 * g, ink, 0.95f * g);
		glow(p, at, 6 + 14 * g, ink, g);
		const double ray = 34 * g * g;
		p->setPen(QPen(colour(ink, 0.8f * g), 1.2));
		p->drawLine(at - QPointF(ray, 0), at + QPointF(ray, 0));
		p->drawLine(at - QPointF(0, ray), at + QPointF(0, ray));
		p->setPen(Qt::NoPen);
		p->setBrush(colour(paper, g * 1.6f));
		p->drawEllipse(at, 1.4 + 4.6 * g, 1.4 + 4.6 * g);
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

namespace {
// A harp's shape: the low strings long, the high ones short, all ending on one line. Of the height.
constexpr float stringsEnd = 0.9f;
float string_top(float across) { return 0.085f + 0.335f * ease(0.f, 1.f, across); }
Colour string_ink(float across) {
	constexpr Colour amber{1.f, 0.74f, 0.45f};
	return across < 0.55f ? mix(signalRed, amber, ease(0.f, 0.55f, across)) : mix(amber, paper, ease(0.55f, 0.85f, across));
}

// What the strings are strung on: a curved bridge above, a straight rail below, a pin at each end.
QImage harp(QSize size) {
	QImage image(size, QImage::Format_ARGB32_Premultiplied);
	image.fill(Qt::transparent);
	QPainter p(&image);
	p.setRenderHint(QPainter::Antialiasing);
	const double w = size.width(), h = size.height(), thick = h * 0.019;
	QPainterPath above;
	for (int i = 0; i <= 160; ++i) {
		const double across = 0.004 + 0.992 * i / 160, x = across * w;
		const double y = string_top(unit(float((across * StereoArt::kStrings - 0.5) / (StereoArt::kStrings - 1)))) * h - thick * 0.35;
		if (i == 0) above.moveTo(x, y);
		else above.lineTo(x, y);
	}
	QPainterPath below;
	below.moveTo(0.004 * w, stringsEnd * h + thick * 0.35);
	below.lineTo(0.996 * w, stringsEnd * h + thick * 0.35);
	const auto bar = [&](const QPainterPath& path, QColor body, QColor edge) {
		for (int i = 4; i > 0; --i) {                          // its shadow
			p.setPen(QPen(QColor(0, 0, 0, 26), thick + 3.0 * i, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
			p.drawPath(path.translated(0, thick * 0.35));
		}
		p.setPen(QPen(edge, thick, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
		p.drawPath(path);
		p.setPen(QPen(body, thick - 2, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
		p.drawPath(path.translated(0, 1));
	};
	bar(above, QColor(62, 42, 34), QColor(116, 84, 68));
	bar(below, QColor(38, 38, 40), QColor(82, 80, 80));
	const double pin = std::max(1.6, h * 0.0042);
	for (int s = 0; s < StereoArt::kStrings; ++s) {
		const double x = (s + 0.5) * w / StereoArt::kStrings;
		for (const double y : {string_top(float(s) / (StereoArt::kStrings - 1)) * h - thick * 0.35, stringsEnd * h + thick * 0.35}) {
			p.setPen(Qt::NoPen);
			p.setBrush(QColor(20, 15, 12));
			p.drawEllipse(QPointF(x, y + 0.6), pin + 1, pin + 1);
			p.setBrush(QColor(186, 146, 84));
			p.drawEllipse(QPointF(x, y), pin, pin);
			p.setBrush(QColor(246, 222, 170));
			p.drawEllipse(QPointF(x - pin * 0.3, y - pin * 0.3), pin * 0.4, pin * 0.4);
		}
	}
	return image;
}
}

// How bright that is, at five places across each string and twelve down the picture.
void StereoArt::see_strings() {
	const auto luminance = [](Colour c) {
		const auto linear = [](float v) { return v = unit(v), v * (v * (v * 0.3053f + 0.6822f) + 0.0125f); };     // (nearly)
		return 0.2126f * linear(c.r) + 0.7152f * linear(c.g) + 0.0722f * linear(c.b);
	};
	const Colour night{qRed(ground) / 255.f, qGreen(ground) / 255.f, qBlue(ground) / 255.f};
	const float thin = float(0.6 * kStrings / std::max(320., width())), cell = 1.f / kInString;     // (in widths of a string's strip)
	const float dark = luminance(night);
	for (int j = 0; j < kDownString; ++j) {
		const float y = (float(j) + 0.5f) / kDownString;
		const auto down = [y](int s) {
			const float top = string_top(float(s) / (kStrings - 1));
			return (y - top) / (stringsEnd - top);
		};
		for (int s = 0; s < kStrings; ++s) {
			const float a = amp_[size_t(s)], at = down(s);
			const bool on = at > 0 && at < 1;
			const float lens = on ? float(std::sin(M_PI * at)) : 0, half = 0.46f * a * (lens + (float(std::abs(std::sin(2 * M_PI * at))) - lens) * pinch_[size_t(s)]);
			const float outer = 0.12f + 0.28f * a, inner = 0.22f + 0.45f * a, line = unit(0.20f + 0.25f * level_[size_t(s)] + 0.85f * a);
			const Colour ink = string_ink(float(s) / (kStrings - 1));
			for (int i = 0; i < kInString; ++i) {
				const float x = (float(i) + 0.5f) * cell - 0.5f;
				Colour behind = night;
				for (int k = std::max(0, s - 3); k <= std::min(kStrings - 1, s + 3); ++k) {
					const float b = amp_[size_t(k)], here = down(k), off = (x + float(s - k)) / (1 + 2.2f * b);
					if (b < 0.12f || here <= 0 || here >= 1 || std::abs(off) >= 1) continue;
					behind = behind + string_ink(float(k) / (kStrings - 1)) * (b * b * 0.13f * float(std::sin(M_PI * here)) * (1 - off * off) * (1 - off * off));
				}
				// What of the cell each layer covers, the string itself over the blur's middle, that over its edge.
				const auto covered = [&](float reach) { return std::max(0.f, std::min(x + cell / 2, reach) - std::max(x - cell / 2, -reach)) / cell; };
				const auto over = [&](Colour c, float much) { return c * (1 - much) + ink * much; };
				const float far = on ? covered(half) : 0, near = on ? covered(half * 0.45f) : 0, string = on ? covered(thin) : 0;
				const Colour edge = over(behind, outer), middle = over(edge, inner);
				strings_seen_[size_t((j * kStrings + s) * kInString + i)] = string * luminance(over(half > thin ? middle : behind, line)) +
					(1 - string) * (near * luminance(middle) + (far - near) * luminance(edge) + (1 - far) * (behind.r + behind.g > night.r + night.g ? luminance(behind) : dark));
			}
		}
	}
}

// Every string has a strip of the picture for itself, so its blur is a run of pixels in each row
// and is written as that: as shapes it took ten times as long.
void StereoArt::paintStrings(QPainter* painter) {
	const QRectF bounds = boundingRect();
	const QSize size = painter->deviceTransform().mapRect(bounds).size().toSize();
	if (size.isEmpty()) return;
	if (canvas_.size() != size) canvas_ = QImage(size, QImage::Format_RGB32);
	constexpr int steps = 256;
	static const auto lens = [] {                           // half the width of the blur, down the string
		std::array<float, steps + 1> v;
		for (int i = 0; i <= steps; ++i) v[size_t(i)] = float(std::sin(M_PI * i / steps));
		return v;
	}();
	static const auto halves = [] {                         // and where it swings in two halves
		std::array<float, steps + 1> v;
		for (int i = 0; i <= steps; ++i) v[size_t(i)] = float(std::abs(std::sin(2 * M_PI * i / steps)));
		return v;
	}();
	const float spacing = float(size.width()) / kStrings, thin = float(0.6 * size.width() / bounds.width());
	const Colour night{qRed(ground) / 255.f, qGreen(ground) / 255.f, qBlue(ground) / 255.f};
	const int stride = int(canvas_.bytesPerLine() / 4);
	QRgb* const pixels = reinterpret_cast<QRgb*>(canvas_.bits());
	const auto rgb = [](Colour c) { return qRgb(qRound(unit(c.r) * 255), qRound(unit(c.g) * 255), qRound(unit(c.b) * 255)); };
	// The light a ringing string throws on what is round it, worked out for a line in every four.
	std::vector<float> lit(size_t(size.width() * 3));
	std::vector<QRgb> behind(size_t(size.width()));
	for (int y = 0; y < size.height(); y += 4) {
		std::fill(lit.begin(), lit.end(), 0.f);
		for (int s = 0; s < kStrings; ++s) {
			const float a = drawn_[0][size_t(s)], t = float(s) / (kStrings - 1), top = size.height() * string_top(t), bottom = size.height() * stringsEnd;
			if (a < 0.12f || y < top || y > bottom) continue;
			const float light = a * a * 0.13f * lens[size_t(std::clamp(int((y - top) / (bottom - top) * steps), 0, steps))], reach = spacing * (1 + 2.2f * a), x = (float(s) + 0.5f) * spacing;
			const Colour tone = string_ink(t) * light;
			for (int px = std::max(0, int(x - reach)) & ~1; px <= std::min(size.width() - 1, int(x + reach)); px += 2) {
				const float off = (px + 1 - x) / reach, f = (1 - off * off) * (1 - off * off) * (std::abs(off) < 1 ? 1.f : 0.f);
				float* const to = lit.data() + 3 * px;
				to[0] += tone.r * f, to[1] += tone.g * f, to[2] += tone.b * f;
			}
		}
		for (int px = 0; px + 1 < size.width(); px += 2) behind[size_t(px)] = behind[size_t(px + 1)] = rgb(night + Colour{lit[size_t(3 * px)], lit[size_t(3 * px + 1)], lit[size_t(3 * px + 2)]});
		for (int k = y; k < std::min(size.height(), y + 4); ++k) std::copy(behind.begin(), behind.end(), pixels + k * stride);
	}
	for (int s = 0; s < kStrings; ++s) {
		const float t = float(s) / (kStrings - 1);
		const float a = drawn_[0][size_t(s)];
		const Colour tone = string_ink(t);
		const float x = (float(s) + 0.5f) * spacing, top = size.height() * string_top(t), bottom = size.height() * stringsEnd;
		// The blur, widest at its middle, in two layers for a soft edge, and the string itself:
		// faint at rest, bright while it rings. Each covers what is below it in part.
		const float wide = a > 0.004f ? spacing * 0.46f * a : 0;
		const float outer = 0.12f + 0.28f * a, inner = 0.22f + 0.45f * a, line = unit(0.20f + 0.25f * drawn_[1][size_t(s)] + 0.85f * a);
		const QRgb ink = rgb(tone);
		const auto over = [&](QRgb& to, float below) {                    // (`below` of what is there stays)
			const int k = int(below * 256 + 0.5f);
			to = qRgb((qRed(to) * k + qRed(ink) * (256 - k)) >> 8, (qGreen(to) * k + qGreen(ink) * (256 - k)) >> 8, (qBlue(to) * k + qBlue(ink) * (256 - k)) >> 8);
		};
		const int first = std::max(0, int(x - std::max(wide, thin))), last = std::min(size.width() - 1, int(x + std::max(wide, thin)));
		for (int y = std::max(0, int(top)); y < std::min(size.height(), int(std::ceil(bottom))); ++y) {
			const float here = std::min(float(y + 1), bottom) - std::max(float(y), top);         // the ends share a row
			const size_t down = size_t(std::clamp(int((y + 0.5f - top) / (bottom - top) * steps + 0.5f), 0, steps));
			const float half = wide * (lens[down] + (halves[down] - lens[down]) * drawn_[2][size_t(s)]);
			QRgb* const row = pixels + y * stride;
			const bool whole = here >= 1;
			const int from = std::max(first, int(x - std::max(half, thin))), to = std::min(last, int(x + std::max(half, thin)));
			for (int px = from; px <= to; ++px) {
				// Most lie whole in one layer, clear of the string.
				const float off = std::abs(px + 0.5f - x);
				if (whole && off >= thin + 0.5f) {
					if (off <= half * 0.45f - 0.5f) { over(row[px], (1 - outer) * (1 - inner)); continue; }
					if (off <= half - 0.5f && off >= half * 0.45f + 0.5f) { over(row[px], 1 - outer); continue; }
				}
				const auto covered = [&](float reach) { return here * std::max(0.f, std::min(float(px + 1), x + reach) - std::max(float(px), x - reach)); };
				const float below = (1 - outer * covered(half)) * (1 - inner * covered(half * 0.45f)) * (1 - line * covered(thin));
				if (below < 1) over(row[px], below);
			}
		}
	}
	if (plate_.size() != size) {
		plate_ = harp(size);
		// Little of it is not empty: note where, so that only that is laid over the strings.
		runs_.clear();
		for (int y = 0; y < size.height(); ++y) {
			const QRgb* const row = reinterpret_cast<const QRgb*>(plate_.constScanLine(y));
			for (int x = 0; x < size.width();) {
				while (x < size.width() && !qAlpha(row[x])) ++x;
				const int from = x;
				while (x < size.width() && qAlpha(row[x])) ++x;
				if (x > from) runs_.push_back({y, from, x});
			}
		}
	}
	for (const auto& [y, from, to] : runs_) {
		const QRgb* const over = reinterpret_cast<const QRgb*>(plate_.constScanLine(y));
		QRgb* const row = pixels + y * stride;
		for (int x = from; x < to; ++x) {
			const int below = 256 - qAlpha(over[x]) - (qAlpha(over[x]) >> 7);
			row[x] = qRgb(qRed(over[x]) + (qRed(row[x]) * below >> 8), qGreen(over[x]) + (qGreen(row[x]) * below >> 8), qBlue(over[x]) + (qBlue(row[x]) * below >> 8));
		}
	}
	painter->drawImage(bounds, canvas_);
}
