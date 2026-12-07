// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The desktop's way of talking to a media player (MPRIS, over the session bus): media keys, the
// panel's media widget, remote controls on a phone. Arietta appears there as
// org.mpris.MediaPlayer2.arietta.
#include <QDBusAbstractAdaptor>
#include <QDBusObjectPath>
#include <QStringList>
#include <QVariantMap>

class Playback;

// org.mpris.MediaPlayer2: the program itself.
class MprisRoot : public QDBusAbstractAdaptor {
	Q_OBJECT
	Q_CLASSINFO("D-Bus Interface", "org.mpris.MediaPlayer2")
	Q_PROPERTY(bool CanQuit READ yes CONSTANT)
	Q_PROPERTY(bool CanRaise READ yes CONSTANT)
	Q_PROPERTY(bool HasTrackList READ no CONSTANT)
	Q_PROPERTY(QString Identity READ identity CONSTANT)
	Q_PROPERTY(QString DesktopEntry READ desktopEntry CONSTANT)
	Q_PROPERTY(QStringList SupportedUriSchemes READ schemes CONSTANT)
	Q_PROPERTY(QStringList SupportedMimeTypes READ kinds CONSTANT)

public:
	explicit MprisRoot(QObject* parent) : QDBusAbstractAdaptor(parent) {}
	bool yes() const { return true; }
	bool no() const { return false; }
	QString identity() const { return QStringLiteral("Arietta"); }
	QString desktopEntry() const { return QStringLiteral(ARIETTA_APP_ID); }
	QStringList schemes() const { return {QStringLiteral("file")}; }      // Arietta plays files
	QStringList kinds() const;

public slots:
	void Raise();
	void Quit();

signals:
	void raiseAsked();
};

// org.mpris.MediaPlayer2.Player: what plays, and the keys.
class MprisPlayer : public QDBusAbstractAdaptor {
	Q_OBJECT
	Q_CLASSINFO("D-Bus Interface", "org.mpris.MediaPlayer2.Player")
	Q_PROPERTY(QString PlaybackStatus READ playbackStatus)
	Q_PROPERTY(QString LoopStatus READ loopStatus WRITE setLoopStatus)
	Q_PROPERTY(double Rate READ one WRITE setRate)
	Q_PROPERTY(bool Shuffle READ shuffle WRITE setShuffle)
	Q_PROPERTY(QVariantMap Metadata READ metadata)
	Q_PROPERTY(double Volume READ volume WRITE setVolume)
	Q_PROPERTY(qlonglong Position READ position)
	Q_PROPERTY(double MinimumRate READ one CONSTANT)
	Q_PROPERTY(double MaximumRate READ one CONSTANT)
	Q_PROPERTY(bool CanGoNext READ canGo)
	Q_PROPERTY(bool CanGoPrevious READ canGo)
	Q_PROPERTY(bool CanPlay READ canGo)
	Q_PROPERTY(bool CanPause READ canGo)
	Q_PROPERTY(bool CanSeek READ canSeek)
	Q_PROPERTY(bool CanControl READ yes CONSTANT)

public:
	MprisPlayer(QObject* parent, Playback* playback);
	QString playbackStatus() const;
	QString loopStatus() const;
	void setLoopStatus(const QString& status);
	double one() const { return 1.0; }
	void setRate(double) {}
	bool shuffle() const;
	void setShuffle(bool shuffle);
	QVariantMap metadata() const;
	double volume() const;
	void setVolume(double volume);
	qlonglong position() const;
	bool canGo() const;
	bool canSeek() const;
	bool yes() const { return true; }

public slots:
	void Next();
	void Previous();
	void Pause();
	void PlayPause();
	void Stop();
	void Play();
	void Seek(qlonglong offset);
	void SetPosition(const QDBusObjectPath& track, qlonglong position);
	void OpenUri(const QString& uri);

signals:
	void Seeked(qlonglong position);

private:
	void tell(const QStringList& properties);      // PropertiesChanged for these
	QDBusObjectPath trackPath() const;

	Playback* playback_;
	double last_position_ = 0;
};

// Puts the two on the bus. False if there is no session bus or the name is taken.
bool start_mpris(QObject* owner, Playback* playback, MprisRoot** root = nullptr);
