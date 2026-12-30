// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "sound_rows.h"

#include <QQuickWindow>
#include <QRunnable>
#include <QSGTexture>
#include <QSGTextureProvider>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <utility>

class SoundRows::Provider : public QSGTextureProvider {
public:
	std::unique_ptr<QSGTexture> made;
	QSGTexture* texture() const override { return made.get(); }
};

namespace {
void put(QImage& image, int x, int row, double value) {
	const int v = int(std::lround(std::clamp(std::isfinite(value) ? value : 0.0, 0.0, 1.0) * 65535));
	uchar* const at = image.scanLine(row) + x * 4;
	at[0] = uchar(v >> 8), at[1] = uchar(v & 255), at[2] = 0, at[3] = 255;
}
}

double SoundRows::value(const QImage& image, int x, int row) {
	const uchar* const at = image.constScanLine(row) + x * 4;
	return (at[0] * 256 + at[1]) / 65535.0;
}

SoundRows::SoundRows(QQuickItem* parent) : QQuickItem(parent) { setFlag(ItemHasContents); }

SoundRows::~SoundRows() { drop(); }

void SoundRows::setSound(SoundPictures* sound) {
	if (sound_ == sound) return;
	if (sound_) disconnect(sound_, &SoundPictures::changed, this, &SoundRows::capture);
	sound_ = sound;
	stretch_ = 0, rows_ = 0;
	if (sound_) {
		connect(sound_, &SoundPictures::changed, this, &SoundRows::capture);
		capture();
	}
	emit soundChanged();
}

void SoundRows::capture() {
	const int wide = of_ == Bars ? 48 : of_ == Lines ? 500 : SoundPictures::kBands;
	const int each = of_ == Bars ? 1 : of_ == Lines ? kLines : kSpectra, high = of_ == Bars ? 2 : 2 * each;
	const bool anew = image_.width() != wide || image_.height() != high;
	if (anew) {
		image_ = QImage(wide, high, QImage::Format_RGBX8888);
		image_.fill(Qt::black);
	}
	const double now = sound_->position();
	const bool jumped = anew || stretch_ != sound_->stretch() || now < at_ || now - at_ > 0.5;
	const double seconds = jumped ? 0 : now - at_;
	stretch_ = sound_->stretch(), at_ = now;
	if (of_ == Bars) {
		const QList<qreal> bars = sound_->bars(), peaks = sound_->barPeaks();
		for (int k = 0; k < wide; ++k) put(image_, k, 0, bars.value(k)), put(image_, k, 1, peaks.value(k));
		rows_ = 1;
	} else {
		// The rows before go down by one as each step of the sound's time is over, and what was shown last becomes the first of them.
		const int first = of_ == Lines ? 1 : 2;
		const double step = of_ == Lines ? kLineStep : kSpectraStep;
		if (jumped) rows_ = first, since_ = 0;
		else if ((since_ += seconds) >= step) {
			for (int c = 0; c < 2; ++c) {
				for (int row = each - 1; row > first; --row) std::memcpy(image_.scanLine(c * each + row), image_.constScanLine(c * each + row - 1), size_t(image_.bytesPerLine()));
				std::memcpy(image_.scanLine(c * each + first), image_.constScanLine(c * each), size_t(image_.bytesPerLine()));
			}
			since_ = std::fmod(since_, step);
			rows_ = std::min(each, rows_ + 1);
		}
		phase_ = since_ / step;
		if (of_ == Lines) {
			const QVariantList lines[2] = {sound_->leftLines(), sound_->rightLines()};
			for (int c = 0; c < 2; ++c) {
				const auto line = lines[c].isEmpty() ? QList<QPointF>() : lines[c].first().value<QList<QPointF>>();
				for (int x = 0; x < wide; ++x) put(image_, x, c * each, x < line.size() ? line[x].y() / SoundPictures::kHeight : 0.5);
			}
		} else {
			const QList<QPointF> curves[2] = {sound_->leftCurve(), sound_->rightCurve()};
			if (jumped || held_.size() != size_t(2 * wide)) held_.assign(size_t(2 * wide), 0), held_for_.assign(size_t(2 * wide), 0);
			for (int c = 0; c < 2; ++c)
				for (int x = 0; x < wide; ++x) {
					const float v = x < curves[c].size() ? float(std::abs(curves[c][x].y() / SoundPictures::kHeight - 0.5) * 2) : 0.f;
					float& most = held_[size_t(c * wide + x)];
					float& age = held_for_[size_t(c * wide + x)];
					// (Held for half a second, then coming down until the sound is there again.)
					if ((age += float(seconds)) > 0.5f) most -= 0.45f * float(seconds);
					if (v >= most) most = v, age = 0;
					put(image_, x, c * each, v), put(image_, x, c * each + 1, most);
				}
		}
	}
	emit moved();
	update();
}

QSGTextureProvider* SoundRows::textureProvider() const {
	if (!provider_) provider_ = new Provider;
	return provider_;
}

QSGNode* SoundRows::updatePaintNode(QSGNode* node, UpdatePaintNodeData*) {
	if (!provider_) provider_ = new Provider;
	if (!image_.isNull()) {
		provider_->made.reset(window()->createTextureFromImage(image_));
		if (provider_->made) provider_->made->setFiltering(QSGTexture::Nearest);
		emit provider_->textureChanged();
	}
	return node;                                       // (nothing of its own is drawn)
}

void SoundRows::releaseResources() { drop(); }

// (By the thread that draws, which made it.)
void SoundRows::drop() {
	struct Drop : QRunnable {
		explicit Drop(Provider* p) : provider(p) {}
		void run() override { delete provider; }
		Provider* provider;
	};
	Provider* const gone = std::exchange(provider_, nullptr);
	if (!gone) return;
	if (window()) window()->scheduleRenderJob(new Drop(gone), QQuickWindow::AfterSynchronizingStage);
	else gone->deleteLater();
}
