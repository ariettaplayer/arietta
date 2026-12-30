// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <QObject>
#include <QUrl>
#include <QVariantMap>

#include <atomic>
#include <functional>
#include <thread>

namespace arietta {
struct BackupSummary;
}

class Playback;

// Resolve the selection before taking the instance lock. The original profile stays in place.
class Profiles : public QObject {
	Q_OBJECT
	Q_PROPERTY(QVariantMap status READ status NOTIFY changed)
	Q_PROPERTY(bool canUndo READ canUndo NOTIFY changed)
	Q_PROPERTY(bool canGoToFirst READ canGoToFirst NOTIFY changed)
	Q_PROPERTY(QString current READ current CONSTANT)
public:
	Profiles(const QString& library, const QString& state, QObject* parent = nullptr);
	~Profiles() override;
	void attach(Playback* playback) { playback_ = playback; }
	QString current() const;
	QString state() const;
	bool canUndo() const { return previous_ != active_ && available(previous_); }
	// The library there was before any backup was restored, where "previous" is another.
	bool canGoToFirst() const { return !active_.isEmpty() && !previous_.isEmpty() && available(QString()); }
	QVariantMap status() const { return status_; }
	Q_INVOKABLE void backup(const QUrl& parent);
	Q_INVOKABLE void inspect(const QUrl& source);
	Q_INVOKABLE void cancel();
	Q_INVOKABLE void restore();
	Q_INVOKABLE bool switchProfile(bool undo);
	Q_INVOKABLE bool switchToFirst();
signals:
	void changed();
private:
	QString folder(const QString& id) const;
	bool available(const QString& id) const;
	// Backs up, looks at or restores on a thread of its own (library/profile_backup.h).
	void run(const QString& action, std::function<arietta::BackupSummary()> work);
	void finish(const QString& action, const QVariantMap& summary, const QString& error);
	void fail(const QString& reason);
	bool choose(const QString& id);
	QString original_, state_, active_, previous_, source_, destination_, candidate_;
	QByteArray manifest_;
	QVariantMap status_;
	std::thread worker_;
	bool busy_ = false;
	std::atomic<bool> stop_{false};
	Playback* playback_ = nullptr;
};
