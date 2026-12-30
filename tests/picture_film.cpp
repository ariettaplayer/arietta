// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// Films a picture of the Visuals page as it is drawn, frame by frame, without a window, a sound or a clock: each frame
// is drawn to its end and measured (flash_check.h) before the sound goes on by a sixtieth of a second, so none is lost
// however long it takes, and the first one counts too. tools/flash_films.py runs it over all of them.
//
//   arietta-picture-film PICTURE SOUND:HZ [--lively] [--rate R] [--dsd] [--size W H] [--from S] [--seconds S] [--shot S FILE.png]... [--software] [--busy SEED] [--cost] [--cover FILE]
//
// PICTURE is an ID VisualsPage.qml saves. SOUND is a file of floats in two channels at R samples a second (48000), or one made
// here (noise, tones, tone@PITCH), switched on and off HZ times a second (0: not at all). --dsd: made into DSD64 first.
// --lively: as the pictures are where the listener said that they may flash. --busy: as on a computer that has much
// else to do (busy_times.h), where what counts is what stands on the screen at each sixtieth of a second. Drawn by the
// graphics card through Vulkan, or with --opengl through OpenGL, which is what Qt takes on Linux unless told (needs a display to be had from: Xvfb), or by Qt's software.
// --cover: the album's picture, instead of one of many colours.
// --cost: what a frame costs instead, in milliseconds: this computer's processor (the sound worked out, the picture handed over) and its card.
// Ends with 0 within the limit, 1 over it, 2 where nothing could be measured.
#include <QAnimationDriver>
#include <QGuiApplication>
#include <QImage>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQuickGraphicsConfiguration>
#include <QQuickItem>
#include <QQuickRenderControl>
#include <QQuickRenderTarget>
#include <QQuickWindow>
#include <QTemporaryDir>
#include <QtQml/qqmlextensionplugin.h>
#include <rhi/qrhi.h>
#if QT_CONFIG(vulkan)
#include <QVulkanInstance>
#endif

#include <algorithm>
#include <chrono>
#include <clocale>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <random>
#include <vector>

#include "app/sound_pictures.h"
#include "app/typeface.h"
#include "engine/pcm_to_dsd.h"
#include "engine/tap.h"
#include "busy_times.h"
#include "flash_check.h"

Q_IMPORT_QML_PLUGIN(AriettaPlugin)

namespace {
constexpr int kFps = 60;
int kRate = 48000;

// What the page asks of the player.
class Player : public QObject {
	Q_OBJECT
	Q_PROPERTY(SoundPictures* sound MEMBER sound CONSTANT)
	Q_PROPERTY(QString title MEMBER title CONSTANT)
	Q_PROPERTY(QString artist MEMBER artist CONSTANT)
	Q_PROPERTY(QString albumTitle MEMBER album CONSTANT)
	Q_PROPERTY(QString cover MEMBER cover CONSTANT)
	Q_PROPERTY(double duration MEMBER duration CONSTANT)
	Q_PROPERTY(double position MEMBER position CONSTANT)
	Q_PROPERTY(bool paused MEMBER paused CONSTANT)
public:
	SoundPictures* sound = nullptr;
	QString title = "A Song", artist = "Somebody", album = "An Album", cover;
	double duration = 200, position = 40;
	bool paused = false;
	QVariantMap kept;
	Q_INVOKABLE QVariant setting(const QString& key, const QVariant& otherwise = {}) const { return kept.value(key, otherwise); }
	Q_INVOKABLE void setSetting(const QString& key, const QVariant& value) { kept[key] = value; }
};

// Animations go by the film's time.
class Clock : public QAnimationDriver {
public:
	void pass() { ++frame_; }
	void advance() override { advanceAnimation(); }
	qint64 elapsed() const override { return frame_ * 1000 / kFps; }

private:
	qint64 frame_ = 0;
};

std::vector<float> sound_of(const std::string& what, double seconds) {
	const size_t colon = what.rfind(':');
	if (colon == std::string::npos) return {};
	const std::string kind = what.substr(0, colon);
	const double hz = std::atof(what.c_str() + colon + 1), pitch = kind.starts_with("tone@") ? std::atof(kind.c_str() + 5) : 0;
	std::vector<float> pcm((size_t)(seconds * kRate) * 2);
	std::mt19937 dice(1);
	const auto chance = [&] { return 0.7 * (dice() / 2147483648.0 - 1); };
	if (kind == "noise" || kind == "tones" || pitch > 0) {
		for (size_t i = 0; i < pcm.size() / 2; ++i) {
			const auto wave = [&](double of, double turned = 0) { return std::sin(2 * M_PI * of * (double)i / kRate + turned); };
			pcm[2 * i] = (float)(pitch > 0 ? 0.7 * wave(pitch) : kind == "noise" ? chance() : 0.45 * wave(110) + 0.25 * wave(331));
			pcm[2 * i + 1] = (float)(pitch > 0 ? 0.7 * wave(pitch) : kind == "noise" ? chance() : 0.45 * wave(110, 0.9) + 0.25 * wave(497));
		}
	} else {
		std::ifstream f(kind, std::ios::binary);
		if (!f) return {};
		f.read((char*)pcm.data(), (std::streamsize)(pcm.size() * sizeof(float)));
		pcm.resize((size_t)f.gcount() / 8 * 2);
	}
	for (size_t i = 0; hz > 0 && i < pcm.size() / 2; ++i)
		if (std::fmod((double)i / kRate * hz, 1) >= 0.5) pcm[2 * i] = pcm[2 * i + 1] = 0;
	return pcm;
}

// Whether the page shows something else in the place of a picture that the graphics card did not draw.
bool instead(const QQuickItem* of) {
	if (!of->isVisible() || of->opacity() <= 0) return false;
	const QVariant possible = of->property("possible");
	const auto inside = of->childItems();
	return (possible.isValid() && !possible.toBool()) || std::any_of(inside.begin(), inside.end(), instead);
}

int fail(const char* why) {
	std::printf("not measured: %s\n", why);
	std::fflush(stdout);
	std::_Exit(2);
}
}  // namespace

int main(int argc, char** argv) {
	int picture = -1, width = 1024, height = 576;
	bool lively = false, software = false, opengl = false, dsd = false, cost = false;
	double from = 0, seconds = 3;
	std::string what;
	QString art;
	unsigned busy = 0;
	std::vector<std::pair<double, QString>> shots;
	for (int i = 1; i < argc; ++i) {
		const std::string a = argv[i];
		if (a == "--lively") lively = true;
		else if (a == "--dsd") dsd = true;
		else if (a == "--rate" && i + 1 < argc) kRate = std::atoi(argv[++i]);
		else if (a == "--software") software = true;
		else if (a == "--opengl") opengl = true;
		else if (a == "--cost") cost = true;
		else if (a == "--size" && i + 2 < argc) width = std::atoi(argv[i + 1]), height = std::atoi(argv[i + 2]), i += 2;
		else if (a == "--from" && i + 1 < argc) from = std::atof(argv[++i]);
		else if (a == "--seconds" && i + 1 < argc) seconds = std::atof(argv[++i]);
		else if (a == "--busy" && i + 1 < argc) busy = (unsigned)std::atoi(argv[++i]);
		else if (a == "--cover" && i + 1 < argc) art = QString::fromLocal8Bit(argv[++i]);
		else if (a == "--shot" && i + 2 < argc) shots.emplace_back(std::atof(argv[i + 1]), QString::fromLocal8Bit(argv[i + 2])), i += 2;
		else if (picture < 0) picture = std::atoi(a.c_str());
		else what = a;
	}
	if (picture < 0 || what.empty() || width < 64 || height < 64 || kRate < 8000) return fail("which picture, and to what sound?");

	QQuickWindow::setGraphicsApi(software ? QSGRendererInterface::Software : opengl ? QSGRendererInterface::OpenGL : QSGRendererInterface::Vulkan);
	QGuiApplication app(argc, argv);
	std::setlocale(LC_NUMERIC, "C");
	load_typeface();
	const std::vector<float> pcm = sound_of(what, from + seconds + 2);
	if ((double)pcm.size() / 2 / kRate < from + seconds) return fail("there is not enough of the sound");

	// The sound, heard as far as `heard` says.
	auto tap = std::make_shared<arietta::Tap>();
	SoundPictures sound(tap);
	tap->want(true);
	double heard = 0, now = 0;
	arietta::AudioFormat format;
	format.rate = kRate;
	format.channels = 2;
	format.bits = 32;
	format.pcm = arietta::PcmFormat::F32;
	std::vector<uint8_t> bits;
	if (dsd) {
		arietta::PcmToDsd make(2, (uint32_t)kRate, 2822400);
		const std::vector<double> in(pcm.begin(), pcm.end());
		make.process(in.data(), in.size() / 2, bits);
		make.finish(bits);
		format.kind = arietta::SampleKind::DSD;
		format.rate = 2822400;
		format.bits = 1;
	}
	sound.setFileRate(format.rate);
	tap->begin(&sound, format, [&] { return heard; });
	sound.setClock([&] { return now; });           // (however long a frame takes to draw: the same film every time)
	// (Two seconds ahead of what is heard: the tap keeps no more than half a minute.)
	size_t put = 0;
	const auto feed = [&] {
		const uint8_t* const all = dsd ? bits.data() : reinterpret_cast<const uint8_t*>(pcm.data());
		const size_t to = std::min(dsd ? bits.size() : pcm.size() * sizeof(float), (size_t)((heard + 2) * format.frame_rate()) * format.frame_bytes());
		if (to > put) tap->put(&sound, all + put, to - put, 0);
		put = std::max(put, to);
	};
	feed();

	Clock clock;
	clock.install();
#if QT_CONFIG(vulkan)
	QVulkanInstance vulkan;                          // (goes last)
#endif
	QQuickRenderControl control;
	QQuickWindow window(&control);
	if (cost) {
		QQuickGraphicsConfiguration timed = window.graphicsConfiguration();
		timed.setTimestamps(true);
		window.setGraphicsConfiguration(timed);
	}
	window.setGeometry(0, 0, width, height);
	window.setColor(QColor(19, 19, 22));
	QImage painted;                                  // software: what is drawn into
	std::unique_ptr<QRhiTexture> texture;
	std::unique_ptr<QRhiRenderBuffer> depth;
	std::unique_ptr<QRhiTextureRenderTarget> target;
	std::unique_ptr<QRhiRenderPassDescriptor> pass;
#if QT_CONFIG(vulkan)
	if (!software && !opengl) {
		vulkan.setExtensions(QQuickGraphicsConfiguration::preferredInstanceExtensions());
		if (!vulkan.create()) return fail("no Vulkan here (a display is needed: xvfb-run)");
		window.setVulkanInstance(&vulkan);
	}
#endif
	if (!software) {
		if (!control.initialize()) return fail("no graphics card to draw with");
		QRhi* rhi = control.rhi();
		if (!rhi) return fail("no graphics card to draw with");
		texture.reset(rhi->newTexture(QRhiTexture::RGBA8, QSize(width, height), 1, QRhiTexture::RenderTarget | QRhiTexture::UsedAsTransferSource));
		depth.reset(rhi->newRenderBuffer(QRhiRenderBuffer::DepthStencil, QSize(width, height), 1));
		if (!texture->create() || !depth->create()) return fail("no room on the graphics card");
		QRhiTextureRenderTargetDescription d{QRhiColorAttachment(texture.get())};
		d.setDepthStencilBuffer(depth.get());
		target.reset(rhi->newTextureRenderTarget(d));
		pass.reset(target->newCompatibleRenderPassDescriptor());
		target->setRenderPassDescriptor(pass.get());
		if (!target->create()) return fail("no room on the graphics card");
		window.setRenderTarget(QQuickRenderTarget::fromRhiRenderTarget(target.get()));
	} else {
		painted = QImage(width, height, QImage::Format_RGB32);
		window.setRenderTarget(QQuickRenderTarget::fromPaintDevice(&painted));
	}

	// (A bright cover, and one of many colours: what lies on it and around it is lit by it.)
	QTemporaryDir things;
	QImage cover(600, 600, QImage::Format_RGB32);
	for (int y = 0; y < 600; ++y)
		for (int x = 0; x < 600; ++x) cover.setPixelColor(x, y, QColor::fromHsvF((float)x / 600, 0.75f, 0.55f + 0.45f * (float)y / 600));
	const QString cover_file = things.filePath("cover.png");
	cover.save(cover_file);
	Player player;
	player.sound = &sound;
	player.cover = QUrl::fromLocalFile(art.isEmpty() ? cover_file : art).toString();
	player.kept = {{"visual", picture}, {"flicker", lively ? "fast" : "calm"}};
	int result = 2;
	{
		QQmlEngine engine;
		engine.rootContext()->setContextProperty("playback", &player);
		QQmlComponent component(&engine);
		component.setData("import Arietta\nVisualsPage { wholeScreen: true }", QUrl(QStringLiteral("film.qml")));
		std::unique_ptr<QObject> made(component.create());
		auto* page = qobject_cast<QQuickItem*>(made.get());
		if (!page) {
			std::fprintf(stderr, "%s\n", qPrintable(component.errorString()));
			return fail("the page did not load");
		}
		page->setParentItem(window.contentItem());
		page->setSize(QSizeF(width, height));
		if (page->property("ids").toList().value(page->property("mode").toInt()).toInt() != picture) return fail("there is no such picture");

		FlashCheck check(width, height, kFps);
		std::vector<double> drawing, working, card;          // (milliseconds)
		const auto clocked = [](std::vector<double>& into, auto what) {
			const auto from = std::chrono::steady_clock::now();
			what();
			into.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - from).count());
		};
		QByteArray before;
		int moved = 0;
		const auto draw = [&](bool counts, double at) {
			control.polishItems();
			QByteArray frame;
			if (cost && !software) {
				control.beginFrame();
				clocked(drawing, [&] { control.sync(), control.render(); });
				control.endFrame();
				control.rhi()->finish();
				if (const double took = control.commandBuffer()->lastCompletedGpuTime(); took > 0) card.push_back(took * 1000);
				return true;
			}
			if (software) {
				clocked(drawing, [&] { control.sync(), control.render(); });
				frame = QByteArray((const char*)painted.constBits(), painted.sizeInBytes());
			} else {
				QRhiReadbackResult back;
				control.beginFrame();
				control.sync();
				control.render();
				QRhiResourceUpdateBatch* u = control.rhi()->nextResourceUpdateBatch();
				u->readBackTexture(QRhiReadbackDescription(texture.get()), &back);
				control.commandBuffer()->resourceUpdate(u);
				control.endFrame();
				frame = back.data;
			}
			if (frame.size() != (qsizetype)width * height * 4) return false;
			if (!counts) return true;
			check.frame((const uint8_t*)frame.constData(), (size_t)width * 4, software ? 2 : 0, software ? 0 : 2);
			moved += frame != before;
			before = frame;
			while (!shots.empty() && at >= shots.front().first - 1e-6) {
				QImage((const uchar*)frame.constData(), width, height, software ? QImage::Format_RGB32 : QImage::Format_RGBX8888).copy().save(shots.front().second);
				shots.erase(shots.begin());
			}
			return true;
		};
		// What is loaded and drawn once (canvases, textures) comes first; the picture has faded in by then.
		for (int i = 0; i < 40; ++i) {
			QCoreApplication::processEvents();
			clock.pass();
			clock.advance();
			if (!draw(false, 0)) return fail("a frame could not be read back");
		}
		const int frames = (int)std::lround(seconds * kFps);
		BusyTimes times(busy);
		double last = 0;
		int drawn = 0;
		for (int i = 0; i < frames; ++i) {
			const double seen = (double)(i + 1) / kFps;
			clock.pass();
			const auto go = [&](double at) {
				now = at;
				heard = busy ? times.place(from + now) : from + now;
				feed();
				clocked(working, [&] {
					sound.step(std::min(now - last, 0.25));
					QCoreApplication::sendPostedEvents();
					clock.advance();
				});
				last = now;
			};
			bool fresh = !busy;
			if (!busy) go(seen);
			else for (double at; times.draws(seen, at); fresh = true) go(at);
			if (fresh) {
				++drawn;
				if (!draw(true, from + now)) return fail("a frame could not be read back");
				continue;
			}
			if (before.isEmpty()) before = QByteArray((qsizetype)width * height * 4, 0);
			check.frame((const uint8_t*)before.constData(), (size_t)width * 4, software ? 2 : 0, software ? 0 : 2);
		}
		if (cost) {
			const auto middle = [](std::vector<double> v, double part) {
				if (v.empty()) return 0.0;
				std::sort(v.begin(), v.end());
				return v[std::min(v.size() - 1, size_t(part * double(v.size())))];
			};
			std::printf("%d x %d, a frame in the middle (and one of a hundred): worked out in %.2f ms (%.2f), handed over in %.2f (%.2f), drawn by the card in %.2f (%.2f)%s\n", width, height,
			            middle(working, 0.5), middle(working, 0.99), middle(drawing, 0.5), middle(drawing, 0.99), middle(card, 0.5), middle(card, 0.99), instead(page) ? " (what is there without a graphics card)" : "");
			std::fflush(stdout);
			std::_Exit(0);
		}
		const FlashCheck::Result r = check.result();
		const bool other = instead(page);
		if (other && !software) return fail("the graphics card did not draw it, and what is there instead is another picture");
		// A picture that shows nothing or stands still has not been measured, whatever the numbers say.
		if (r.frames < kFps) return fail("less than a second");
		// (It may stand for a while where it would flash.)
		if (moved < drawn / 10) return fail(("the picture hardly moved (" + std::to_string(moved) + " of " + std::to_string(r.frames) + " frames)").c_str());
		std::printf("%d of %d frames new, %.0f %% of a field at a moment (%.0f %% in a second), %.1f a second at once; red %.0f %%, %.1f; brightest %.3f, on average %.4f%s: %s\n",
		            moved, r.frames, 100 * r.scattered, 100 * r.spots, r.together, 100 * r.red_scattered, r.red_together, r.brightest, r.light, other ? " (what is there without a graphics card)" : "", r.within() ? "within" : "OVER");
		result = r.within() ? 0 : 1;
		made.reset();
	}
	tap->end(&sound);
	clock.uninstall();
	target.reset();
	pass.reset();
	depth.reset();
	texture.reset();
	control.invalidate();
	return result;
}

#include "picture_film.moc"
