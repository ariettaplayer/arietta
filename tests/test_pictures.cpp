// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// The pictures to the music: that they do not flash to sound that goes off and on, and are left alone by music; how loud
// the last seconds were; and what becomes of those drawn on the graphics card where it fails.
#include <gtest/gtest.h>

#include <QCoreApplication>
#include <QFile>
#include <QPainter>
#include <QPainterPath>
#include <rhi/qrhi.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <numeric>
#include <random>
#include <regex>
#include <set>
#include <string>
#include <vector>

#include "app/card_item.h"
#include "app/card_made.h"
#include "app/city_light.h"
#include "app/city_scene.h"
#include "app/city_view.h"
#include "app/sound_pictures.h"
#include "app/sound_rows.h"
#include "app/spectral_history.h"
#include "app/stereo_art.h"
#include "app/vectorscope.h"
#include "busy_times.h"
#include "engine/tap.h"
#include "flash_check.h"
#include "heard.h"

namespace {
std::string words(const FlashCheck::Result& r) { return std::to_string(r.scattered) + " of a field, " + std::to_string(r.together) + " a second at once, brightest " + std::to_string(r.brightest); }

// The oscilloscope's lines as VisualsPage.qml draws them on the screen, but for their glow; brought to the size of the film.
void paint_lines(QPainter& p, SoundPictures& sound) {
	const double wide = sound.screen().width(), tall = sound.screen().height();
	p.setRenderHint(QPainter::Antialiasing);
	p.scale(p.device()->width() / wide, p.device()->width() / wide);
	for (int c = 0; c < 2; ++c) {
		const QVariantList lines = c ? sound.rightLines() : sound.leftLines();
		if (lines.isEmpty()) continue;
		p.save();
		p.translate(52, tall * (0.07 + 0.43 * c));
		p.scale((wide - 80) / SoundPictures::kWidth, 0.43 * tall / SoundPictures::kHeight);
		p.setPen(QPen(QColor(c ? "#77FFFB" : "#FF9570"), 3.2));
		p.drawPolyline(QPolygonF(lines.first().value<QList<QPointF>>()));
		p.restore();
	}
}
// And the bars.
void paint_bars(QPainter& p, SoundPictures& sound) {
	const QList<qreal> bars = sound.bars();
	const double wide = sound.screen().width(), foot = sound.screen().height() - 34, high = foot - 40, slot = (wide - 80) / 48;
	p.scale(p.device()->width() / wide, p.device()->width() / wide);
	for (int i = 0; i < bars.size(); ++i) {
		QLinearGradient light(0, foot - high * bars[i], 0, foot);
		light.setColorAt(0, QColor("#F3EFE7"));
		light.setColorAt(0.18, QColor("#FFC1A5"));
		light.setColorAt(1, QColor(255, 90, 54, 41));
		p.fillRect(QRectF(40 + (i + 0.225) * slot, foot - high * bars[i], 0.55 * slot, high * bars[i]), light);
	}
}
// Both as a graphics card draws them, in the light their shaders give (ScopeLines.qml and TubeBars.qml, whose places these are).
QColor grey(double light) {
	const double v = light <= 0.0031308 ? 12.92 * light : 1.055 * std::pow(light, 1 / 2.4) - 0.055;
	return QColor::fromRgbF((float)v, (float)v, (float)v);
}
void paint_threads(QPainter& p, SoundPictures& sound) {
	const double wide = sound.screen().width(), tall = sound.screen().height();
	p.setRenderHint(QPainter::Antialiasing);
	p.scale(p.device()->width() / wide, p.device()->width() / wide);
	for (int c = 0; c < 2; ++c) {
		const QVariantList lines = c ? sound.rightLines() : sound.leftLines();
		if (lines.isEmpty()) continue;
		QPolygonF line;
		for (const QPointF& at : lines.first().value<QList<QPointF>>())
			line << QPointF(52 + at.x() / SoundPictures::kWidth * (wide - 80), tall * (0.07 + 0.43 * c + 0.43 * at.y() / SoundPictures::kHeight));
		p.setPen(QPen(grey(c ? 0.82 : 0.55), std::max(1.8, 0.0032 * (wide - 80))));
		p.drawPolyline(line);
	}
}
void paint_tubes(QPainter& p, SoundPictures& sound) {
	const QList<qreal> bars = sound.bars();
	const double wide = sound.screen().width(), tall = sound.screen().height(), foot = tall - std::max(30.0, 2.6 * std::clamp(tall * 0.0165, 11.0, 26.0)), high = foot - 40, slot = (wide - 80) / 48;
	p.scale(p.device()->width() / wide, p.device()->width() / wide);
	for (int i = 0; i < bars.size(); ++i) {
		QLinearGradient light(0, foot - high * bars[i], 0, foot);
		for (const auto& [at, much] : {std::pair{0., 0.90}, {0.15, 0.81}, {0.25, 0.67}, {0.35, 0.45}, {0.4, 0.31}, {0.47, 0.17}, {0.58, 0.06}, {0.72, 0.025}, {1., 0.015}}) light.setColorAt(at, grey(much));
		p.fillRect(QRectF(40 + (i + 0.185) * slot, foot - high * bars[i], 0.63 * slot, high * bars[i]), light);
	}
}
// The spectrogram too, for which it is brought up to date by the sound.
void show(SpectralHistory& history, SoundPictures& sound) {
	history.setSize(sound.screen() - QSizeF(92, 66));
	history.setProperty("screen", sound.screen().width());
	QObject::connect(&sound, &SoundPictures::spectrumFrame, &history, [&](quint64 stretch, double at, const QList<qreal>& left, const QList<qreal>& right, double top, double now) { history.append(stretch, at, left, right, top, now); });
}
void paint_history(QPainter& p, SoundPictures& sound, SpectralHistory& history) {
	const double wide = sound.screen().width();
	p.scale(p.device()->width() / wide, p.device()->width() / wide);
	p.translate(68, 24);
	history.paint(&p);
}
FlashCheck::Result film(Heard& it, double seconds, const std::function<void(QPainter&)>& paint) {
	QImage image(512, (int)std::lround(512 * it.sound.shape()), QImage::Format_RGB32);
	FlashCheck check(image.width(), image.height(), 60);
	it.to(it.heard + seconds, [&] {
		image.fill(QColor(19, 19, 22));
		QPainter p(&image);
		paint(p);
		p.end();
		check.frame(image.constBits(), (size_t)image.bytesPerLine(), 2, 0);
	});
	return check.result();
}

// Soundstage's lines, their middles and their glow, as stageshow.frag has them (which tools/flash_films.py films itself).
void paint_stage(QPainter& p, const CityLight& light, const SoundPictures& sound) {
	const double wide = sound.screen().width(), tall = sound.screen().height();
	const auto of = CityLight::plot_of(wide, tall);
	p.setRenderHint(QPainter::Antialiasing);
	p.scale(p.device()->width() / wide, p.device()->width() / wide);
	p.translate((of[0] + of[2] / 2) * wide, (of[1] + of[3]) * tall);
	p.scale(of[2] * wide / 1376, of[3] * tall / 768);
	p.setPen(Qt::NoPen);
	const auto ink = [&](int i) {
		constexpr double hz[8] = {20, 70, 180, 450, 1200, 3500, 9000, 24000};
		static const QColor is[8] = {"#FF745E", "#FF8237", "#FFB43E", "#FFE390", "#54FFD0", "#24DFFF", "#539AFF", "#AE8AFF"};
		const double at = 20 * std::pow(light.top / 20, (i + 0.5) / SoundPictures::kBands);
		int k = 0;
		while (k < 6 && at > hz[k + 1]) ++k;
		const float t = (float)std::clamp(std::log(at / hz[k]) / std::log(hz[k + 1] / hz[k]), 0., 1.), e = t * t * (3 - 2 * t);
		const auto mix = [e](float a, float b) { return a + (b - a) * e; };
		return QColor::fromRgbF(mix(is[k].redF(), is[k + 1].redF()), mix(is[k].greenF(), is[k + 1].greenF()), mix(is[k].blueF(), is[k + 1].blueF()));
	};
	const auto with = [](QColor c, double alpha) { c.setAlphaF((float)std::clamp(alpha, 0., 1.)); return c; };
	const auto place = [&](int i) { return QPointF(688 * light.stage[(size_t)i][0], -(i + 0.5) * 6.4); };
	const auto reach = [&](int i) { return 26 + 452. * light.width[(size_t)i]; };
	for (const auto& [high, much, more] : {std::tuple{96., 0.86 * 6.4 / 96, 54.}, {24., 0.78 * 6.4 / 24 / 2, 12.}, {12., 0.78 * 6.4 / 12 / 2, 4.}})
		for (int i = 0; i < SoundPictures::kBands; ++i) {
			const double s = light.stage[(size_t)i][1];
			if (s < 0.01) continue;
			const QPointF at = place(i);
			p.fillRect(QRectF(at.x() - reach(i) - more, at.y() - high / 2, 2 * (reach(i) + more), high), with(ink(i), much * s * (0.38 + 0.62 * s)));
			p.fillRect(QRectF(at.x() - 32 - more, at.y() - high / 2, 2 * (32 + more), high), with(ink(i), much * std::min(1., 1.23 * s)));
		}
	for (int i = 0; i < SoundPictures::kBands; ++i) {
		const double s = light.stage[(size_t)i][1], a = std::pow(s, 0.69);
		if (s < 0.01) continue;
		const QPointF at = place(i);
		const auto pointed = [&](double half, double high) { return QPolygonF({at - QPointF(half, 0), at - QPointF(0, high), at + QPointF(half, 0), at + QPointF(0, high)}); };
		p.setBrush(with(ink(i), 0.22 * a)), p.drawPolygon(pointed(reach(i), 3.2));
		p.fillRect(QRectF(at.x() - reach(i), at.y() - 0.65, 2 * reach(i), 1.3), with(ink(i), 0.8 * a));
		const QColor c = ink(i);
		const auto pale = [&](float v) { return v + (1 - v) * (0.32f + 0.68f * (float)s); };
		p.setBrush(with(QColor::fromRgbF(pale(c.redF()), pale(c.greenF()), pale(c.blueF())), a)), p.drawPolygon(pointed(26, 3.2));
	}
}
}  // namespace

// The hardest there is for each: a tone that fills the oscilloscope, a chord or noise for the others, off and on so many
// times a second. Until 2026-12-26 every one of these went over the limit for flashing somewhere among them.
class OffAndOn : public ::testing::TestWithParam<double> {};
TEST_P(OffAndOn, DoesNotMakeThePicturesFlash) {
	const double hz = GetParam();
	// (On a wide screen and on one of four by three, where the same field is a smaller part of the height.)
	for (const bool card : {false, true}) {
		const std::string how = card ? " by a card: " : ": ";
		for (const QSizeF screen : {QSizeF(1024, 576), QSizeF(1024, 768)}) {
			Heard it(gated(hz, [](double t) { return 0.5 * std::sin(2 * M_PI * 3750 * t); }), 5);
			it.sound.setCard(card);
			it.sound.setProperty("screen", screen);
			const auto r = film(it, 3, [&](QPainter& p) { (card ? paint_threads : paint_lines)(p, it.sound); });
			EXPECT_TRUE(r.within()) << "the lines" << how << words(r);
			EXPECT_GT(r.brightest, 0.1) << "and they are seen, until they have gone off and on too often";
		}
		for (const QSizeF screen : {QSizeF(1024, 576), QSizeF(1024, 768)}) {
			Heard it(gated(hz, chord), 5);
			it.sound.setCard(card);
			it.sound.setProperty("screen", screen);
			const auto r = film(it, 3, [&](QPainter& p) { (card ? paint_tubes : paint_bars)(p, it.sound); });
			EXPECT_TRUE(r.within()) << "the bars" << how << words(r);
		}
	}
	{
		Heard it(gated(hz, chord), 5);
		StereoArt art;
		art.setPicture(StereoArt::Resonance);
		art.setSize(QSizeF(512, 288));
		art.setSound(&it.sound);
		const auto r = film(it, 3, [&](QPainter& p) { art.paint(&p); });
		EXPECT_TRUE(r.within()) << "the strings: " << words(r);
	}
	{
		Heard it(gated(hz, [](double t) { return 0.6 * noise(t); }), 7);
		SpectralHistory history;
		show(history, it.sound);
		const auto r = film(it, 5, [&](QPainter& p) { paint_history(p, it.sound, history); });
		EXPECT_TRUE(r.within()) << "the spectrogram: " << words(r);
		EXPECT_GT(r.brightest, 0.02);
	}
	{
		// (Drawn on the graphics card: tools/flash_films.py films that. One sound for both sides is the brightest, two are the widest.)
		for (const bool two : {false, true}) {
			Heard it([=](double t) -> std::array<double, 2> {
				if (std::fmod(t * hz, 1) >= 0.5) return {};
				return {0.6 * noise(t), 0.6 * noise(two ? t + 100 : t)};
			}, 5);
			CityLight light;
			const auto r = film(it, 3, [&](QPainter& p) { light.follow(it.sound), paint_stage(p, light, it.sound); });
			EXPECT_TRUE(r.within()) << "the stage" << (two ? " of two sounds: " : ": ") << words(r);
			EXPECT_GT(r.brightest, 0.03);
		}
	}
}
INSTANTIATE_TEST_SUITE_P(Pictures, OffAndOn, ::testing::Values(2.9, 3.4, 5.0, 10.0), [](const auto& of) { return "At" + std::to_string((int)std::lround(of.param * 10)) + "TenthsOfHertz"; });

// The same pictures as it happens to come (busy_times.h): a frame that is not there in time stands on the screen until the next is, and what
// counts is what is seen, by the clock on the wall. How often the sound goes off and on, for how long and from where, what sound it is
// and the shape of the screen are made up from the seed too. ARIETTA_TEST_FLASH_SEEDS=FROM:COUNT tries others.
struct Busy : BusyTimes {
	double hz, on, from, across, tall;
	explicit Busy(unsigned seed) : BusyTimes(seed), hz(one_of({2.9, 3.2, 3.4, 3.7, 4, 4.5, 5, 6, 8, 10}) + part() * 0.2), on(one_of({0.5, 0.5, 0.3, 0.7})), from(0.5 + part()) {
		constexpr double sizes[][2] = {{1024, 576}, {1024, 768}, {1920, 1080}, {3840, 2160}, {2560, 1080}, {900, 560}, {560, 315}, {480, 854}, {540, 960}, {1080, 1920}};
		const auto& size = sizes[dice() % std::size(sizes)];
		across = size[0], tall = size[1];
	}
	std::string words() const {
		return "on " + std::to_string(hz) + " times a second for " + std::to_string(on) + " of it from " + std::to_string(from) + ", " + std::to_string((int)across) + " by " + std::to_string((int)tall) + ", " + BusyTimes::words();
	}
	// `drawn` for each frame that is drawn, `seen` for each sixtieth of a second.
	void run(Heard& it, double seconds, const std::function<void()>& drawn, const std::function<void()>& seen) {
		double last = 0;
		for (int i = 1; i <= (int)(seconds * 60); ++i) {
			for (double at; draws(i / 60., at); last = at) {
				it.now = at;
				it.heard = place(from + at);
				it.sound.step(std::min(at - last, 0.25));
				drawn();
			}
			seen();
		}
	}
	// (`size` across: where thin lines count, no smaller than they can be drawn with.)
	FlashCheck::Result film(Heard& it, double seconds, const std::function<void(QPainter&)>& paint, int size) {
		QImage image(size, (int)std::lround(size * tall / across), QImage::Format_RGB32);
		image.fill(Qt::black);
		FlashCheck check(image.width(), image.height(), 60, 3);
		run(it, seconds, [&] {
			image.fill(QColor(19, 19, 22));
			QPainter p(&image);
			paint(p);
		}, [&] { check.frame(image.constBits(), (size_t)image.bytesPerLine(), 2, 0); });
		return check.result();
	}
};
// A wave that comes again and again, of upright strokes at places of its own in either channel (what the oscilloscope holds still).
struct Strokes {
	std::array<std::vector<float>, 2> of;
	explicit Strokes(std::mt19937 dice) {
		const auto part = [&] { return dice() / 4294967296.0; };
		const size_t period = 200 + dice() % 1400;
		// In every so many of the screen's 1024 pixels (1600 samples lie side by side), or anywhere.
		const double every = part() < 0.5 ? 12 : 4 + 20 * part(), wide = every * (0.15 + 0.7 * part()), where = every * part();
		const bool comb = part() < 0.6;
		for (auto& side : of) {
			float v = 0.6f;
			for (size_t i = 0; i < period; ++i) {
				if (comb) v = std::fmod(52 + 944 * (double)i / 1600 + every - where, every) < wide ? 0.6f : -0.6f;
				else if (part() < 0.08) v = (float)(1.4 * part() - 0.7);
				side.push_back(v);
			}
			side.front() = 0.8f, side.back() = -0.7f;
		}
	}
	std::array<double, 2> operator()(double t) const { const size_t i = (size_t)std::llround(t * kRate); return {of[0][i % of[0].size()], of[1][i % of[1].size()]}; }
};
// (The meter says that it is over half a flash before WCAG does, which wants more than three of them. The gates keep to three or two, and
// what they do not know of the picture may be that half.)
bool allowed(const FlashCheck::Result& r) { return r.scattered <= 0.25 && r.together < 4 && r.red_scattered <= 0.25 && r.red_together < 4; }
class OffAndOnWhenBusy : public ::testing::TestWithParam<unsigned> {};
TEST_P(OffAndOnWhenBusy, DoesNotMakeThePicturesFlash) {
	const unsigned seed = GetParam();
	const auto film = [&](const Sound& of, const std::function<std::function<void(QPainter&)>(Heard&)>& picture, int size = 256) {
		Busy busy(seed);
		Heard it([&](double t) -> std::array<double, 2> { return std::fmod(t * busy.hz, 1) < busy.on ? of(t) : std::array<double, 2>{}; }, 7);
		it.sound.setProperty("screen", QSizeF(busy.across, busy.tall));
		return busy.film(it, 4, picture(it), size);
	};
	const std::string how = Busy(seed).words();
	const double pitch = 700 + 3800 * Busy(seed + 1).part();
	// A band of frequencies, as wide as it may be: nine tones or many, or noise.
	const double low = 0.3 + 0.55 * Busy(seed + 2).part(), wide = 0.02 + 0.12 * Busy(seed + 3).part();
	const auto both = [](double v) -> std::array<double, 2> { return {v, v}; };
	const auto tone = [&](double t) { return both(0.5 * std::sin(2 * M_PI * pitch * t)); };
	const auto chords = [&](double t) { return both(chord(t)); };
	const auto hiss = [&](double t) { return both(0.6 * noise(t)); };
	const auto band = [&](double t) {
		double v = 0;
		for (int i = 0; i < 9; ++i) v += std::sin(2 * M_PI * 20 * std::pow(1000, low + wide * i / 9) * t) / 9;
		return both(v);
	};
	for (const bool card : {false, true}) {
		const std::string by = card ? " by a card: " : ": ";
		const auto line = [card](Heard& it) { it.sound.setCard(card); return [&it, card](QPainter& p) { (card ? paint_threads : paint_lines)(p, it.sound); }; };
		// (At half of its size a thin line is painted wider than it is, by up to five hundredths of a field: over the limit there, it is filmed as it is.)
		const auto thin = [&](const Sound& of) { const auto r = film(of, line, 512); return allowed(r) ? r : film(of, line, 1024); };
		const auto lines = thin(tone);
		EXPECT_TRUE(allowed(lines)) << "the lines" << by << words(lines) << "; " << how;
		const auto strokes = thin(Strokes(std::mt19937(seed)));
		EXPECT_TRUE(allowed(strokes)) << "the lines of strokes" << by << words(strokes) << "; " << how;
		const auto bars = film(chords, [card](Heard& it) { it.sound.setCard(card); return [&it, card](QPainter& p) { (card ? paint_tubes : paint_bars)(p, it.sound); }; });
		EXPECT_TRUE(allowed(bars)) << "the bars" << by << words(bars) << "; " << how;
	}
	// (In the middle of the screen, 16 by 9.)
	const auto art = [&](int picture, const Sound& of) {
		StereoArt item;
		item.setPicture(picture);
		return film(of, [&](Heard& it) {
			const QSizeF screen = it.sound.screen();
			const bool disc = picture == StereoArt::Vinyl || picture == StereoArt::Constellation;
			const double across = std::min(screen.width(), screen.height() * (disc ? 1 : 16 / 9.)), high = disc ? across : across * 9 / 16, scale = 256 / screen.width();
			item.setSize(QSizeF(across, high));
			item.setSound(&it.sound);
			return [&item, screen, across, high, scale](QPainter& p) { p.scale(scale, scale), p.translate((screen.width() - across) / 2, (screen.height() - high) / 2), item.paint(&p); };
		});
	};
	const auto strings = art(StereoArt::Resonance, chords);
	EXPECT_TRUE(allowed(strings)) << "the strings: " << words(strings) << "; " << how;
	for (const int picture : {StereoArt::Soundstage, StereoArt::Constellation, StereoArt::Vinyl}) {
		const auto r = art(picture, picture == StereoArt::Constellation ? Sound(chords) : Sound(hiss));
		EXPECT_TRUE(allowed(r)) << "picture " << picture << ": " << words(r) << "; " << how;
	}
	Vectorscope scope;
	scope.setProperty("calm", true);
	const auto thread = film(hiss, [&](Heard& it) {
		const double wide = it.sound.screen().width(), high = it.sound.screen().height(), side = 0.87 * std::min(wide, high);
		scope.setSize(QSizeF(side, side));
		scope.setSound(&it.sound);
		return [&scope, wide, high, side](QPainter& p) { p.scale(256 / wide, 256 / wide), p.translate((wide - side) / 2, (high - side) / 2), scope.paint(&p); };
	});
	EXPECT_TRUE(allowed(thread)) << "the vectorscope: " << words(thread) << "; " << how;
	for (const bool narrow : {false, true}) {
		SpectralHistory history;
		const auto columns = film(narrow ? Sound(band) : Sound(hiss), [&](Heard& it) {
			show(history, it.sound);
			return [&](QPainter& p) { paint_history(p, it.sound, history); };
		}, 512);
		EXPECT_TRUE(allowed(columns)) << "the spectrogram" << (narrow ? " of a band: " : ": ") << words(columns) << "; " << how;
	}
	CityLight light;
	const auto stage = film(hiss, [&](Heard& it) { return [&](QPainter& p) { light.follow(it.sound), paint_stage(p, light, it.sound); }; }, 512);
	EXPECT_TRUE(allowed(stage)) << "the stage: " << words(stage) << "; " << how;
}
std::vector<unsigned> flash_seeds() {
	unsigned from = 1, count = 1;
	const char* const asked = std::getenv("ARIETTA_TEST_FLASH_SEEDS");
	// (Two, and those that went over the limit until 2026-12-28: a narrow band on an upright screen, and what began with a frame that no gate had seen.)
	if (!asked) return {1, 2, 20000424, 50000004, 50000035};
	std::sscanf(asked, "%u:%u", &from, &count);
	std::vector<unsigned> seeds(count);
	std::iota(seeds.begin(), seeds.end(), from);
	return seeds;
}
INSTANTIATE_TEST_SUITE_P(Pictures, OffAndOnWhenBusy, ::testing::ValuesIn(flash_seeds()));

// Two strips change places for a tenth of a second, then two others, and so on: each time an eighth of the picture's middle
// lights up while as much beside it goes out. That is one flash of both.
TEST(Pictures, TheGateCountsWhatRisesAndWhatFallsTogether) {
	const auto stood = [](int pulses) {
		FlashGate gate(64, 36, FlashGate::Little);
		std::vector<float> light(64 * 36);
		for (int frame = -72; frame < 60; ++frame) {       // (still for more than a second at first)
			const int pulse = frame >= 0 && frame % 12 >= 6 && frame / 12 < pulses ? frame / 12 : -1;
			for (size_t i = 0; i < light.size(); ++i) {
				const int strip = (int)(i % 64) / 4;
				light[i] = strip < 4 && ((strip % 2 == 1) != (pulse >= 0 && pulse % 2 == strip / 2)) ? 1.f : 0.f;
			}
			if (!gate.lets(2 + frame / 60., light)) return frame;
		}
		return -1;
	};
	EXPECT_EQ(stood(2), -1);
	EXPECT_EQ(stood(4), 42) << "as the fourth flash would begin";
}

// Whatever is to be shown, and whenever: patches that light up and go out each for itself, all together or by turns.
TEST(Pictures, TheGateLetsNothingPassThatIsOverTheLimit) {
	int over = 0, stood = 0;
	for (unsigned seed = flash_seeds().front(); seed < flash_seeds().front() + 5 * flash_seeds().size(); ++seed) {
		for (const bool gated : {false, true}) {
			BusyTimes times(seed);
			const double often = times.one_of({0.02, 0.05, 0.1, 0.2}), all = times.one_of({0, 0.3, 1});
			const int large = (int)times.one_of({1, 2, 4});
			std::array<bool, 16 * 9> lit{};
			FlashGate gate(64, 36, FlashGate::Little);
			QImage image(128, 72, QImage::Format_RGB32), next = image;
			image.fill(Qt::black);
			FlashCheck check(128, 72, 60);
			for (int frame = 0; frame < 240; ++frame) {
				if (times.part() < often * all) for (bool& patch : lit) patch = !patch;
				for (int y = 0; y < 9; y += large)
					for (int x = 0; x < 16; x += large)
						if (times.part() < often * (1 - all))
							for (int j = y; j < std::min(9, y + large); ++j)
								for (int i = x; i < x + large; ++i) lit[(size_t)(j * 16 + i)] ^= true;
				for (double at; times.draws(frame / 60., at);) {
					std::vector<float> light(64 * 36);
					for (size_t i = 0; i < light.size(); ++i) light[i] = lit[i / 64 / 4 * 16 + i % 64 / 4] ? 0.6f : 0.f;
					if (!gated || gate.lets(at, light)) {
						for (int y = 0; y < 72; ++y)
							for (int x = 0; x < 128; ++x) next.setPixel(x, y, lit[(size_t)(y / 8 * 16 + x / 8)] ? qRgb(203, 203, 203) : qRgb(0, 0, 0));
						image = next;
					}
					stood += gated && gate.stands();
				}
				check.frame(image.constBits(), (size_t)image.bytesPerLine(), 2, 0);
			}
			if (gated) EXPECT_TRUE(check.result().within()) << "seed " << seed << ": " << words(check.result()) << "; " << times.words();
			else over += !check.result().within();
		}
	}
	EXPECT_GT(over, 2 * (int)flash_seeds().size());
	EXPECT_GT(stood, 0);
}

// Music with drums is no such sound: what is drawn is what is heard.
TEST(Pictures, MusicIsLeftAsItIs) {
	const auto song = [](double t) -> std::array<double, 2> {
		const double kick = std::fmod(t, 0.5), hat = std::fmod(t + 0.25, 0.5);
		const double drums = 0.5 * std::exp(-kick * 18) * std::sin(2 * M_PI * 55 * t) + 0.12 * std::exp(-hat * 40) * noise(t);
		return {0.6 * chord(t) + drums, 0.6 * chord(t + 0.003) + drums};
	};
	Heard it(song, 9);
	std::vector<double> bar(48, 0);
	double most = 0;
	int stood = 0;
	QVariantList line;
	it.to(8, [&] {
		stood += it.sound.leftLines().value(0) == line.value(0);
		line = it.sound.leftLines(), (void)it.sound.rightLines();
		const auto bars = it.sound.bars();
		for (int i = 0; i < bars.size(); ++i) most = std::max(most, bar[(size_t)i] - bars[i]), bar[(size_t)i] = bars[i];
	});
	EXPECT_GT(most, 0.01);
	EXPECT_LE(stood, 1) << "each frame has a line of its own";
}

// In a window taller than wide the calm oscilloscope moves with the music as well: its waves are as tall as in one of 16 to 9 (at the
// height of the window the gate had them stand for half of a song). Lively ones have all of it.
TEST(Pictures, TheCalmOscilloscopeMovesOnAnUprightScreenToo) {
	const auto song = [](double t) -> std::array<double, 2> {
		const double kick = std::fmod(t, 0.4), v = 0.5 * std::exp(-kick * 9) * (chord(t) + std::sin(2 * M_PI * 70 * t));
		return {v, v};
	};
	const auto look = [&](const char* pace, QSizeF screen) {
		Heard it(song, 9);
		it.sound.setProperty("screen", screen);
		it.sound.setProperty("card", true);
		it.sound.setProperty("pace", QString::fromLatin1(pace));
		int stood = 0;
		double tall = 0;
		QVariantList line;
		it.to(8, [&] {
			stood += it.sound.leftLines().value(0) == line.value(0);
			line = it.sound.leftLines(), (void)it.sound.rightLines();
			for (const QPointF& p : line.value(0).value<QList<QPointF>>()) tall = std::max(tall, std::abs(p.y() / 500 - 0.5));
		});
		return std::pair{stood, tall};
	};
	const auto wide = look("calm", {1024, 576}), upright = look("calm", {540, 960}), lively = look("fast", {540, 960});
	EXPECT_LE(upright.first, 12) << "of 480 frames";
	EXPECT_NEAR(upright.second / wide.second, (9 / 16.) / (960 / 540.), 0.02);
	EXPECT_NEAR(lively.second, wide.second, 0.02);
	EXPECT_LE(lively.first, 1);
}

TEST(Pictures, AStringDiesAwayAsItDoesByItself) {
	Heard it([](double t) -> std::array<double, 2> { const double v = t < 2 ? 0.6 * chord(t) : 0; return {v, v}; }, 4);
	StereoArt art;
	art.setPicture(StereoArt::Resonance);
	art.setSound(&it.sound);
	it.to(2.3);
	const auto then = art.strings();
	it.to(2.8);
	// (A low one in a second and a half, a high one in four tenths.)
	int rang = 0;
	for (size_t i = 0; i < then.size(); ++i) {
		if (then[i] < 0.3f) continue;
		++rang;
		EXPECT_NEAR(art.strings()[i] / then[i], std::exp(-0.5 / (1.6 * std::pow(0.25, (double)i / (double)(then.size() - 1)))), 0.02) << "string " << i;
	}
	EXPECT_GT(rang, 3);
}

// The last three seconds, each part of them counting as much as the others (EBU Tech 3341, "short-term"), however long ago in
// them it was; and for as long as one listens.
TEST(Pictures, ABurstCountsTheSameWhereverInTheLastThreeSecondsItWas) {
	Heard it([](double t) -> std::array<double, 2> { const double v = t >= 4 && t < 4.4 ? 0.1 * std::sin(2 * M_PI * 997 * t) : 0; return {v, v}; }, 9);
	const double expected = -20 + 10 * std::log10(0.4 / 3);
	it.to(4.5);
	EXPECT_NEAR(it.sound.lufs(), expected, 0.1);
	it.to(5.8);
	EXPECT_NEAR(it.sound.lufs(), expected, 0.1);
	it.to(6.9);
	EXPECT_NEAR(it.sound.lufs(), expected, 0.1);
	it.to(7.6);
	EXPECT_LT(it.sound.lufs(), -60);
}

// What the shaders draw from is what the sound was: now to the last bit but two, before as it was shown then, and nothing of what was
// before a jump.
TEST(Pictures, TheRowsForTheShadersHoldWhatWasShown) {
	constexpr double fine = 1. / 65535;
	// (Louder on the left from half a second to the next, so that no two moments are alike.)
	Heard it([](double t) -> std::array<double, 2> { const double v = std::sin(2 * M_PI * (300 + 200 * t) * t); return {0.7 * std::fmod(t, 0.5) * 2 * v, 0.3 * v}; }, 12);
	it.sound.setProperty("pace", QStringLiteral("fast"));
	SoundRows bars, lines, spectra;
	bars.setProperty("of", SoundRows::Bars), lines.setProperty("of", SoundRows::Lines), spectra.setProperty("of", SoundRows::Spectra);
	for (SoundRows* rows : {&bars, &lines, &spectra}) rows->setSound(&it.sound);
	struct Shown {
		std::array<QList<QPointF>, 2> line, curve;
		std::array<std::array<double, SoundPictures::kBands>, 2> most;
	};
	std::vector<Shown> shown;
	const auto look = [&] {
		shown.push_back({{it.sound.leftLines().value(0).value<QList<QPointF>>(), it.sound.rightLines().value(0).value<QList<QPointF>>()}, {it.sound.leftCurve(), it.sound.rightCurve()}, {}});
		for (int c = 0; c < 2; ++c)
			for (int x = 0; x < SoundPictures::kBands; ++x) shown.back().most[(size_t)c][(size_t)x] = SoundRows::value(spectra.image(), x, c * SoundRows::kSpectra + 1);
	};
	const auto line_at = [](const Shown& of, int c, int x) { return of.line[(size_t)c].value(x).y() / SoundPictures::kHeight; };
	const auto curve_at = [](const Shown& of, int c, int x) { return std::abs(of.curve[(size_t)c].value(x).y() / SoundPictures::kHeight - 0.5) * 2; };
	// Which moment a row holds: the frames back to the one that is the same in every place, or -1.
	const auto moment = [&](const QImage& image, int row, int wide, const std::function<double(const Shown&, int)>& at) {
		for (size_t back = 0; back < shown.size(); ++back) {
			bool same = true;
			for (int x = 0; same && x < wide; ++x) same = std::abs(SoundRows::value(image, x, row) - std::clamp(at(shown[shown.size() - 1 - back], x), 0., 1.)) <= fine;
			if (same) return (int)back;
		}
		return -1;
	};
	it.to(4, look);
	ASSERT_EQ(lines.rows(), SoundRows::kLines);
	ASSERT_EQ(spectra.rows(), SoundRows::kSpectra);
	const QList<qreal> high = it.sound.bars(), peaks = it.sound.barPeaks();
	ASSERT_EQ(high.size(), 48);
	for (int k = 0; k < 48; ++k) {
		EXPECT_NEAR(SoundRows::value(bars.image(), k, 0), high[k], fine);
		EXPECT_NEAR(SoundRows::value(bars.image(), k, 1), peaks[k], fine);
	}
	EXPECT_GT(*std::max_element(high.begin(), high.end()), 0.5) << "and there is something";
	for (int c = 0; c < 2; ++c) {
		// (A step is five or six frames of the oscilloscope, two or three of the spectra.)
		for (int row = 0, before = -1; row < SoundRows::kLines; ++row) {
			const int back = moment(lines.image(), c * SoundRows::kLines + row, 500, [&](const Shown& of, int x) { return line_at(of, c, x); });
			EXPECT_GT(back, before) << "line " << row << " of " << c;
			EXPECT_NEAR(back, row ? (row - 1 + lines.phase()) * SoundRows::kLineStep * 60 : 0, 2.1) << "line " << row << " of " << c;
			before = back;
		}
		for (int row = 2, before = 0; row < SoundRows::kSpectra; ++row) {
			const int back = moment(spectra.image(), c * SoundRows::kSpectra + row, SoundPictures::kBands, [&](const Shown& of, int x) { return curve_at(of, c, x); });
			EXPECT_GT(back, before) << "spectrum " << row << " of " << c;
			EXPECT_NEAR(back, (row - 2 + spectra.phase()) * SoundRows::kSpectraStep * 60, 2.1) << "spectrum " << row << " of " << c;
			before = back;
		}
		EXPECT_EQ(moment(spectra.image(), c * SoundRows::kSpectra, SoundPictures::kBands, [&](const Shown& of, int x) { return curve_at(of, c, x); }), 0);
		// The highest: goes up only with the sound, waits there for half a second, and comes down no faster than it should.
		int rises = 0, wrong = 0;
		for (int x = 0; x < SoundPictures::kBands; ++x) {
			size_t since = 0;
			for (size_t i = 1; i < shown.size(); ++i) {
				const double v = std::clamp(curve_at(shown[i], c, x), 0., 1.), held = shown[i].most[(size_t)c][(size_t)x], before = shown[i - 1].most[(size_t)c][(size_t)x];
				wrong += held < v - 2 * fine;
				if (held > before + 2 * fine) {
					wrong += std::abs(held - v) > 2 * fine;
					since = i, ++rises;
				} else if (std::abs(held - v) <= 2 * fine) since = i;
				else wrong += held < before - (i - since < 29 ? 2 * fine : 0.45 / 60 + 2 * fine);
			}
		}
		EXPECT_EQ(wrong, 0);
		EXPECT_GT(rises, 100);
	}
	// A jump: of what was before it nothing is left.
	it.heard = 8;
	it.to(8.001, look);                              // (one frame)
	EXPECT_EQ(lines.rows(), 1);
	EXPECT_EQ(spectra.rows(), 2);
	for (int c = 0; c < 2; ++c)
		for (int x = 0; x < SoundPictures::kBands; ++x) EXPECT_NEAR(SoundRows::value(spectra.image(), x, c * SoundRows::kSpectra + 1), std::clamp(curve_at(shown.back(), c, x), 0., 1.), 2 * fine) << x;
	it.to(8.2, look);
	EXPECT_LE(lines.rows(), 3);
	EXPECT_LE(spectra.rows(), 6);
}

// The minute before is of the stretch being heard, a reading each quarter of a second, and leaves out what nobody looked at.
TEST(Pictures, TheMinuteOfLoudnessKnowsWhatItDidNotHear) {
	Heard it([](double t) -> std::array<double, 2> { const double v = 0.1 * std::sin(2 * M_PI * 997 * t); return {v, v}; }, 30);
	it.to(5);
	const qsizetype before = it.sound.minute().size();
	EXPECT_NEAR(before, 16, 2);
	it.heard = 9;                                    // (another picture, for four seconds)
	it.to(11);
	const auto minute = it.sound.minute();
	const auto unknown = std::count_if(minute.begin(), minute.end(), [](qreal v) { return std::isnan(v); });
	EXPECT_NEAR(unknown, 16, 2);
	EXPECT_NEAR(minute.size(), before + 16 + 8, 4);
	EXPECT_NEAR(minute.last(), -20, 0.1);
	// Four readings a second, from the first four tenths on: a minute of them is a minute.
	it.to(29);
	EXPECT_NEAR(it.sound.minute().size() - minute.size(), 18 * 4, 1);
	// Something else: from the beginning.
	it.tap->end(&it.sound);
	it.heard = 0.5;
	it.begin();
	it.to(1.5);
	EXPECT_LE(it.sound.minute().size(), 5);
}

TEST(Pictures, AStreetWhoseCardHasNoRoomIsNoStreetAndNoCrash) {
	fails_and_comes_back<City>([](City& c, Card& card) { c.init(card.rhi.get(), card.pass.get(), city::Harbour); },
	                           [](City& c, Card& card, QRhiCommandBuffer* cb) { c.draw(cb, card.target.get(), CityLight{}); });
}

// What the renderer finds out reaches the item without its asking, and never one that is gone.
TEST(Pictures, AnItemIsToldThatItsCardDoesNotDrawIt) {
	struct Item : CardItem {
		Item() : CardItem(nullptr) {}
		QQuickRhiItemRenderer* createRenderer() override { return nullptr; }
	};
	auto item = std::make_unique<Item>();
	item->setSize(QSizeF(100, 100));
	int told = 0;
	QObject::connect(item.get(), &CardItem::worksChanged, [&] { ++told; });
	CardItem::Teller teller;
	teller.meet(item.get());
	teller.tell(true, true);
	QCoreApplication::processEvents();
	EXPECT_EQ(told, 0);
	teller.tell(false, true);
	QCoreApplication::processEvents();
	EXPECT_EQ(told, 1);
	EXPECT_FALSE(item->works());
	// No room at that size: asked again at another.
	item->setSize(QSizeF(50, 50));
	EXPECT_TRUE(item->works());
	teller.meet(item.get());
	teller.tell(false, false);
	QCoreApplication::processEvents();
	EXPECT_FALSE(item->works());
	item->setSize(QSizeF(60, 60));
	EXPECT_FALSE(item->works()) << "a card that never can is not asked again";
	teller.meet(item.get());
	item.reset();
	teller.tell(true, true);
	QCoreApplication::processEvents();
}

// One that can be drawn again shows what is heard then, also where nothing plays any more and no change of the sound comes; until
// then nothing is worked out for it.
TEST(Pictures, AStageThatCanBeDrawnAgainShowsWhatIsHeardThen) {
	Heard it([](double t) -> std::array<double, 2> { const double v = 0.5 * std::sin(2 * M_PI * 440 * t); return {t < 2 ? v : 0, t < 2 ? 0 : v}; }, 5);
	CityView view;
	view.setProperty("place", city::Stage);
	view.setProperty("sound", QVariant::fromValue(&it.sound));
	view.setSize(QSizeF(1000, 500));
	QObject::connect(&it.sound, &SoundPictures::changed, &view, &CityView::capture);
	const auto side = [&] {
		const auto& stage = view.light().stage;
		return (*std::max_element(stage.begin(), stage.end(), [](const auto& a, const auto& b) { return a[1] < b[1]; }))[0];
	};
	it.to(1.5);
	EXPECT_LT(side(), -0.9);
	CardItem::Teller teller;
	teller.meet(&view);
	teller.tell(false, true);
	QCoreApplication::processEvents();
	ASSERT_FALSE(view.works());
	it.to(3.5);
	EXPECT_LT(side(), -0.9);
	view.setSize(QSizeF(500, 250));            // (and nothing is heard from here on)
	ASSERT_TRUE(view.works());
	EXPECT_GT(side(), 0.9);
}

// Where the listener said that they may flash, nothing is held back: every picture goes with sound that goes off and on, frame by
// frame, and the same sound that calm keeps within the limit goes over it.
TEST(Pictures, LivelyHoldsNothingBack) {
	const auto noisy = gated(5, [](double t) { return 0.6 * noise(t); });
	struct Told { FlashCheck::Result lines, columns; int stood = 0; double stage = 0, bars = 0; };      // (these two: how much they move)
	const auto run = [&](const char* pace) {
		Told told;
		{
			Heard it(noisy, 5);
			it.sound.setProperty("pace", QString::fromLatin1(pace));
			it.sound.setProperty("screen", QSizeF(1024, 576));
			QVariantList last;
			told.lines = film(it, 3, [&](QPainter& p) {
				paint_lines(p, it.sound);
				told.stood += it.sound.rightLines() == last;
				last = it.sound.rightLines();
			});
		}
		{
			Heard it(noisy, 7);
			it.sound.setProperty("pace", QString::fromLatin1(pace));
			it.sound.setProperty("screen", QSizeF(1024, 576));
			SpectralHistory history;
			history.setProperty("calm", it.sound.calm());
			show(history, it.sound);
			told.columns = film(it, 5, [&](QPainter& p) { paint_history(p, it.sound, history); });
		}
		{
			Heard it(gated(3, [](double t) { return 0.6 * noise(t); }), 7);
			it.sound.setProperty("pace", QString::fromLatin1(pace));
			it.sound.setProperty("screen", QSizeF(1024, 576));
			CityLight light;
			double stage = 0, bars = 0;
			it.to(6, [&] {
				light.follow(it.sound);
				double now = 0;
				for (const auto& band : light.stage) now += band[1];
				told.stage += std::abs(now - std::exchange(stage, now));
				now = 0;
				for (const qreal bar : it.sound.bars()) now += bar;
				told.bars += std::abs(now - std::exchange(bars, now));
			});
		}
		return told;
	};
	const Told calm = run("calm"), lively = run("fast"), unsaid = run("");
	EXPECT_TRUE(calm.lines.within()) << words(calm.lines);
	EXPECT_FALSE(lively.lines.within()) << words(lively.lines);
	EXPECT_GT(calm.stood, 60) << "the oscilloscope stands where it would flash";
	EXPECT_LE(lively.stood, 1);
	EXPECT_TRUE(calm.columns.within()) << words(calm.columns);
	EXPECT_GT(lively.columns.brightest, 1.3 * calm.columns.brightest) << "the spectrogram is not darkened";
	EXPECT_GT(lively.stage, 1.2 * calm.stage) << "the stage goes with every one of them";
	EXPECT_GT(lively.bars, 1.5 * calm.bars) << "and so do the bars";
	EXPECT_EQ(unsaid.stood, calm.stood) << "calm until it is said";
	EXPECT_EQ(unsaid.stage, calm.stage);
}

// Soundstage: a band is as wide as it is in stereo, whatever its loudness: one sound is narrow, in the middle or beside it, two
// that have nothing in common are wide, and so is one that is opposed in the two channels.
TEST(Pictures, ABandIsAsWideAsItIsInStereo) {
	const auto bass = [](double t) { return std::sin(2 * M_PI * 62 * t) * (0.35 + 0.65 * std::exp(-std::fmod(t, 0.5) / 0.15)); };
	const auto other = [](double t) { return std::sin(2 * M_PI * 61 * t + 3 * std::sin(2 * M_PI * 1.7 * t)) * (0.35 + 0.65 * std::exp(-std::fmod(t, 0.5) / 0.15)); };
	struct Seen { double width = 0, place = 0, bright = 0; };
	const auto look = [](const Sound& of) {
		Heard it(of, 5);
		CityLight light;
		Seen seen;
		int frames = 0;
		it.to(2, [&] { light.follow(it.sound); });
		it.to(4, [&] {
			light.follow(it.sound);
			const auto b = size_t(SoundPictures::kBands * std::log(62. / 20) / std::log(it.sound.top() / 20));
			seen.width = std::max(seen.width, (double)light.width[b]), seen.place += light.stage[b][0], seen.bright = std::max(seen.bright, (double)light.stage[b][1]);
			++frames;
		});
		seen.place /= frames;
		return seen;
	};
	for (const double loud : {0.1, 0.8}) {
		SCOPED_TRACE(loud);
		const Seen middle = look([&](double t) -> std::array<double, 2> { return {loud * bass(t), loud * bass(t)}; });
		const Seen beside = look([&](double t) -> std::array<double, 2> { return {loud * bass(t), 0.25 * loud * bass(t)}; });
		const Seen wide = look([&](double t) -> std::array<double, 2> { return {loud * bass(t), loud * other(t)}; });
		const Seen opposed = look([&](double t) -> std::array<double, 2> { return {loud * bass(t), -loud * bass(t)}; });
		EXPECT_LT(middle.width, 0.02);
		EXPECT_NEAR(middle.place, 0, 0.02);
		EXPECT_LT(beside.width, 0.02);
		EXPECT_NEAR(beside.place, -(1 - 0.0625) / (1 + 0.0625), 0.02);
		EXPECT_GT(wide.width, 0.6);
		EXPECT_GT(opposed.width, 0.95);
	}
	const auto at = [&](double loud) { return look([&, loud](double t) -> std::array<double, 2> { return {loud * bass(t), loud * bass(t)}; }).bright; };
	EXPECT_GT(at(0.8), 1.5 * at(0.1)) << "what loudness adds is light";
}

// Resonance: what all the strings have in common (a drum) leaves them a faint body, and what is a string's own lights it.
TEST(Pictures, AStringIsBrightForWhatIsItsOwn) {
	const auto notes = [](double t) {
		double sum = 0;
		for (const double hz : {130.8, 164.8, 196.0, 261.6}) sum += 0.14 * std::sin(2 * M_PI * hz * t);
		return sum;
	};
	const auto drum = [](double t) { return t < 1 ? 0 : 0.5 * noise(t) * std::exp(-std::fmod(t, 0.5) / 0.05); };
	const auto is_note = [](size_t s) {
		for (const double hz : {130.8, 164.8, 196.0, 261.6})
			if (std::abs((double)s + 0.5 - StereoArt::kStrings * std::log(hz / 20) / std::log(1000.)) < 1.01) return true;
		return false;
	};
	struct Seen { double weakest_note = 1, others = 0, all = 0; int most = 0, frames = 0; };
	const auto look = [&](const std::function<double(double)>& of, double from) {
		Heard it([&](double t) -> std::array<double, 2> { return {of(t), of(t)}; }, 5);
		it.sound.setProperty("pace", QStringLiteral("fast"));
		StereoArt art;
		art.setPicture(StereoArt::Resonance);
		art.setSound(&it.sound);
		it.to(from);
		Seen seen;
		it.to(4, [&] {
			const auto& rings = art.strings();
			int bright = 0;
			double note = 0, sum = 0;
			for (size_t s = 0; s < rings.size(); ++s) {
				bright += rings[s] > 0.3f && !is_note(s);
				if (!is_note(s)) sum += rings[s];
			}
			// (Each note by the brighter of the two strings it may lie between.)
			for (const double hz : {130.8, 164.8, 196.0, 261.6}) {
				const double place = StereoArt::kStrings * std::log(hz / 20) / std::log(1000.) - 0.5;
				note = std::max(rings[size_t(place)], rings[size_t(place) + 1]);
				seen.weakest_note = std::min(seen.weakest_note, note);
			}
			seen.most = std::max(seen.most, bright), seen.others += sum / 50, ++seen.frames;
		});
		seen.others /= seen.frames;
		return seen;
	};
	const Seen chord_alone = look(notes, 1.5), drums = look(drum, 1.5), both = look([&](double t) { return notes(t) + drum(t); }, 1.5);
	EXPECT_GT(chord_alone.weakest_note, 0.4);
	EXPECT_EQ(chord_alone.most, 0) << "only the notes";
	EXPECT_LE(drums.most, 8) << "a drum is no curtain of light";
	EXPECT_GT(drums.others, 0.05) << "but it is felt in all of them";
	EXPECT_GT(both.weakest_note, 0.35) << "a drum leaves the chord to be read";
	EXPECT_LE(both.most, 8);
}

// The two shaders of a pass say the same of the values they share, to the name: OpenGL joins them by that and refuses
// the picture where one says less, which Vulkan lets pass.
TEST(Pictures, TheTwoShadersOfAPassSayTheSameOfWhatTheyShare) {
	const auto said = [](const std::string& name) {
		QFile f(QStringLiteral(":/arietta/shaders/%1.qsb").arg(QString::fromStdString(name)));
		std::map<int, std::string> blocks;
		if (!f.open(QIODevice::ReadOnly)) {
			ADD_FAILURE() << name << " is not there";
			return blocks;
		}
		for (const auto& b : QShader::fromSerialized(f.readAll()).description().uniformBlocks()) {
			std::string& all = blocks[b.binding];
			all = b.structName.toStdString() + ":";
			for (const auto& m : b.members) {
				all += " " + std::to_string(int(m.type)) + " " + m.name.toStdString() + "@" + std::to_string(m.offset);
				for (int n : m.arrayDims) all += "[" + std::to_string(n) + "]";
			}
		}
		return blocks;
	};
	const std::regex pass("\"([a-z]+\\.vert)\", *\"([a-z]+\\.frag)\"");
	std::set<std::pair<std::string, std::string>> passes;
	for (const auto& e : std::filesystem::directory_iterator(std::filesystem::path(ARIETTA_SOURCE_DIR) / "src" / "app")) {
		if (e.path().extension() != ".cpp") continue;
		std::ifstream in(e.path());
		const std::string text((std::istreambuf_iterator<char>(in)), {});
		for (std::sregex_iterator i(text.begin(), text.end(), pass), end; i != end; ++i) passes.emplace((*i)[1], (*i)[2]);
	}
	EXPECT_GE(passes.size(), 13u);
	for (const auto& [vert, frag] : passes) {
		const auto a = said(vert), b = said(frag);
		for (const auto& [binding, block] : a)
			if (const auto other = b.find(binding); other != b.end()) EXPECT_EQ(block, other->second) << vert << " and " << frag;
	}
}

// Looked at again and again with pauses between, the minute stays as long as it was: what was not looked at, and what a reading needs
// before it can be one, are blanks (20 seconds stood 15 apart).
TEST(Pictures, TheMinuteOfLoudnessKeepsItsTimeThroughPauses) {
	Heard it([](double t) -> std::array<double, 2> { const double v = 0.1 * std::sin(2 * M_PI * 997 * t); return {v, v}; }, 30);
	it.to(4);
	const qsizetype before = it.sound.minute().size();
	for (int i = 0; i < 10; ++i) {
		it.heard += 0.8, it.now += 0.8;
		it.to(it.heard + 1.2);
	}
	EXPECT_NEAR(it.sound.minute().size() - before, 80, 2);
}

// Paused, the lines are where the scale beside them is when the window gets another size.
TEST(Pictures, AStagePausedFollowsItsWindow) {
	Heard it([](double t) -> std::array<double, 2> { return {0.3 * std::sin(2 * M_PI * 997 * t), 0}; }, 3);
	CityView view;
	view.setProperty("place", (int)city::Stage);
	view.setProperty("sound", QVariant::fromValue(&it.sound));
	view.setSize(QSizeF(960, 540));
	it.to(1);
	view.capture();
	view.setSize(QSizeF(320, 180));
	const auto is = view.light().plot, wanted = CityLight::plot_of(320, 180);
	for (size_t i = 0; i < 4; ++i) EXPECT_FLOAT_EQ(is[i], wanted[i]) << i;
}

// Notes are as strong at a low rate as at a usual one: the copy's 300 ms are fewer samples there than the longest transform wants.
TEST(Pictures, HeldNotesAreSeenAtLowRatesToo) {
	for (const int rate : {8000, 11025, 16000, 22050, 32000, 44100, 48000, 96000}) {
		SCOPED_TRACE(rate);
		auto tap = std::make_shared<arietta::Tap>();
		double now = 0, heard = 0.5;
		SoundPictures sound{tap};
		sound.setClock([&] { return now; });
		sound.look(true);
		arietta::AudioFormat format;
		format.rate = (uint32_t)rate, format.channels = 2, format.bits = 32, format.pcm = arietta::PcmFormat::F32;
		std::vector<float> pcm((size_t)rate * 3 * 2);
		for (size_t i = 0; i < pcm.size(); ++i) pcm[i] = 0.5f * (float)std::sin(2 * M_PI * 987.77 * (double)(i / 2) / rate);
		tap->begin(&sound, format, [&] { return heard; });
		tap->put(&sound, reinterpret_cast<const uint8_t*>(pcm.data()), pcm.size() * sizeof(float), 0);
		for (int i = 0; i < 60; ++i) heard += 1. / 60, now += 1. / 60, sound.step(1. / 60);
		const auto& notes = sound.notes();
		EXPECT_NEAR(notes[size_t(83 - SoundPictures::kLowNote)], 0.5, 0.09);
		tap->end(&sound);
	}
}
