// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Album pictures for the views ("image://cover/<album>"), read and scaled away from the window's
// thread.
//
// A cover is often a scan of many megabytes, and a page of albums asks for dozens at once. So a
// picture is made small once and the small copy kept: in memory for a while, and as a file in a
// folder for such copies, where the next start finds it. The copies come in a few fixed sizes
// (a view gets the next one up from what it asks for), and each is named after the picture it
// was made from, the size and the time of that file included: a cover that is replaced gets new
// copies, and the old ones go when the folder is tidied.
#include <atomic>
#include <QCache>
#include <QImage>
#include <QMutex>
#include <QQuickAsyncImageProvider>
#include <QThreadPool>

#include <string>

#include "library/library.h"

class CoverProvider : public QQuickAsyncImageProvider {
public:
	// `copies`: the folder for the small copies; empty: none are kept on disk.
	explicit CoverProvider(std::string library_file, QString copies = {});
	~CoverProvider() override;
	QQuickImageResponse* requestImageResponse(const QString& id, const QSize& requested) override;

	// The picture of an album, no smaller than asked for where the picture itself is that large
	// (an empty size: as it is). Null if there is none.
	QImage load(qint64 album, const QSize& requested);
	// The same by the address's part a view asks for: "<album>?<what tells the picture apart>".
	QImage load(const QString& id, const QSize& requested);
	// The size a picture is kept in for a view that asks for `side` points; 0: as it is.
	static int kept_side(int side);
	// The small copy of an album's picture as a file, for those who want a file and not a
	// picture (the desktop's media widget, a note from the desktop): made now if it is not
	// there yet, so not for the window's thread. Empty if the album has no picture, or the
	// copy cannot be written.
	static QString copy_file(const std::string& library_file, const QString& copies, qint64 album, int side);
	// Removes the oldest copies when the folder holds more than `megabytes`.
	void tidy_copies(qint64 megabytes = 512);
	bool closing() const { return closing_; }

private:
	QImage read(const arietta::AlbumRow& album, int side, const QString& copy);

	std::string file_;
	QString copies_;
	QMutex mutex_;                      // for the store of pictures
	QCache<QString, QImage> kept_{48 * 1024};      // in kilobytes
	std::atomic<bool> closing_{false};
	QThreadPool pool_;
};
