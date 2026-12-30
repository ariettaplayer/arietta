// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/cover_provider.h"

#include <QBuffer>
#include <QCryptographicHash>
#include <QDir>
#include <QFileInfo>
#include <QImageReader>
#include <QRunnable>
#include <QSaveFile>

#include <algorithm>
#include <atomic>

#include "library/cover.h"

namespace {

class Response : public QQuickImageResponse, public QRunnable {
public:
	Response(CoverProvider* provider, QString id, const QSize& requested) : provider_(provider), id_(std::move(id)), requested_(requested) { setAutoDelete(false); }
	QQuickTextureFactory* textureFactory() const override { return QQuickTextureFactory::textureFactoryForImage(image_); }
	// Its tile is gone (scrolled away), or the window is.
	void cancel() override { cancelled_ = true; }
	void run() override {
		if (!cancelled_ && !provider_->closing()) image_ = provider_->load(id_, requested_);
		// Now Playing asks for one pixel to tint its background. Average a cached thumbnail.
		if (requested_ == QSize(1, 1) && !image_.isNull()) image_ = image_.scaled(1, 1, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
		emit finished();
	}

private:
	CoverProvider* provider_;
	QString id_;
	QSize requested_;
	QImage image_;
	std::atomic<bool> cancelled_{false};
};

// Reads an image no larger than `side` (0: as it is), scaled while it is read where the format
// can do that: a large scan is then never in memory whole.
QImage read_scaled(QIODevice* from, int side) {
	QImageReader reader(from);
	reader.setAutoTransform(true);
	const QSize full = reader.size();
	if (side > 0 && full.isValid() && (full.width() > side || full.height() > side)) reader.setScaledSize(full.scaled(side, side, Qt::KeepAspectRatio));
	QImage image = reader.read();
	if (!image.isNull() && side > 0 && (image.width() > side || image.height() > side)) image = image.scaled(side, side, Qt::KeepAspectRatio, Qt::SmoothTransformation);
	return image;
}

// The small copy is named after what it was made from: the picture's path, its size and time,
// and the size of the copy. Without the ending, which says the kind of picture.
QString copy_name(const QString& copies, const arietta::AlbumRow& row, int side) {
	const QFileInfo from(QString::fromStdString(row.cover));
	const QByteArray what = QByteArray::fromStdString(row.cover) + '|' + (row.cover_embedded ? '1' : '0') + '|' + QByteArray::number(from.size()) + '|' +
	                        QByteArray::number(from.lastModified().toMSecsSinceEpoch());
	return copies + QLatin1Char('/') + QString::fromLatin1(QCryptographicHash::hash(what, QCryptographicHash::Sha1).toHex()) + QLatin1Char('-') + QString::number(side);
}

// Reads an album's picture at that size and, if `copy` names one, keeps it as that file.
QImage make_small(const arietta::AlbumRow& album, int side, const QString& copy) {
	arietta::Picture picture;
	if (!arietta::load_cover(album, picture, std::string())) return {};   // a picture inside a file: in a helper
	QByteArray bytes = QByteArray::fromRawData((const char*)picture.data.data(), (qsizetype)picture.data.size());
	QBuffer buffer(&bytes);
	buffer.open(QIODevice::ReadOnly);
	const QImage image = read_scaled(&buffer, side);
	if (image.isNull() || copy.isEmpty()) return image;
	// A picture one can see through keeps that (PNG); everything else is a photograph of a sleeve.
	const bool see_through = image.hasAlphaChannel();
	QSaveFile file(copy + QLatin1String(see_through ? ".png" : ".jpg"));
	if (file.open(QIODevice::WriteOnly) && image.save(&file, see_through ? "PNG" : "JPEG", see_through ? -1 : 92)) file.commit();
	return image;
}

}  // namespace

CoverProvider::CoverProvider(std::string library_file, QString copies) : file_(std::move(library_file)), copies_(std::move(copies)) {
	pool_.setMaxThreadCount(3);
	if (!copies_.isEmpty()) {
		QDir().mkpath(copies_);
		pool_.start([this] { tidy_copies(); });
	}
}

CoverProvider::~CoverProvider() {
	closing_ = true;                               // (what has not begun yet is not made any more)
	pool_.waitForDone();
}

int CoverProvider::kept_side(int side) {
	if (side <= 0) return 0;
	for (const int kept : {160, 320, 640, 1280})
		if (side <= kept) return kept;
	return 0;
}

QImage CoverProvider::load(qint64 album, const QSize& requested) { return load(QString::number(album), requested); }

QImage CoverProvider::load(const QString& id, const QSize& requested) {
	// "<album>?<what tells the picture apart>": a picture is kept here by the whole of it, so a
	// picture replaced under the same name (another mark) is read anew.
	const qint64 album = id.section(QLatin1Char('?'), 0, 0).toLongLong();
	const int side = kept_side(std::max(requested.width(), requested.height()));
	const QString key = id + QLatin1Char('/') + QString::number(side);
	{
		QMutexLocker lock(&mutex_);
		if (const QImage* kept = kept_.object(key)) return *kept;
	}
	arietta::AlbumRow row;
	try {
		// The library is opened for this one question and closed again. A connection kept here
		// would be closed whenever Qt lets go of the provider, which at the end of the app may be
		// never: the library file was then left with its latest changes still beside it.
		arietta::Library library(file_);
		if (!library.album(album, row)) return {};
	} catch (const std::exception&) {
		return {};
	}
	if (row.cover.empty()) return {};
	// A picture as it is (side 0) is not copied.
	const QString copy = side > 0 && !copies_.isEmpty() ? copy_name(copies_, row, side) : QString();
	const QImage image = read(row, side, copy);
	if (image.isNull()) return {};
	QMutexLocker lock(&mutex_);
	kept_.insert(key, new QImage(image), (int)(image.sizeInBytes() / 1024) + 1);
	return image;
}

QImage CoverProvider::read(const arietta::AlbumRow& album, int side, const QString& copy) {
	if (!copy.isEmpty())
		for (const char* ending : {".jpg", ".png"}) {
			QImage small(copy + QLatin1String(ending));
			if (!small.isNull()) return small;
		}
	return make_small(album, side, copy);
}

QString CoverProvider::copy_file(const std::string& library_file, const QString& copies, qint64 album, int side) {
	side = kept_side(side);
	if (copies.isEmpty() || side <= 0) return {};
	arietta::AlbumRow row;
	try {
		arietta::Library library(library_file);
		if (!library.album(album, row)) return {};
	} catch (const std::exception&) {
		return {};
	}
	if (row.cover.empty()) return {};
	const QString copy = copy_name(copies, row, side);
	const auto there = [&]() -> QString {
		for (const char* ending : {".jpg", ".png"})
			if (QFileInfo::exists(copy + QLatin1String(ending))) return copy + QLatin1String(ending);
		return {};
	};
	if (const QString file = there(); !file.isEmpty()) return file;
	QDir().mkpath(copies);
	make_small(row, side, copy);
	return there();
}

void CoverProvider::tidy_copies(qint64 megabytes) {
	if (copies_.isEmpty()) return;
	QFileInfoList files = QDir(copies_).entryInfoList(QDir::Files, QDir::Time | QDir::Reversed);       // oldest first
	qint64 total = 0;
	for (const QFileInfo& f : files) total += f.size();
	const qint64 most = megabytes * 1024 * 1024;
	if (total <= most) return;
	// Down to three quarters, so that this is not done again at once.
	for (const QFileInfo& f : files) {
		if (total <= most / 4 * 3) break;
		if (QFile::remove(f.absoluteFilePath())) total -= f.size();
	}
}

QQuickImageResponse* CoverProvider::requestImageResponse(const QString& id, const QSize& requested) {
	auto* response = new Response(this, id, requested);
	pool_.start(response);
	return response;
}
