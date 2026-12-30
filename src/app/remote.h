// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Arietta from a phone: a page in the phone's browser that shows what plays and the library,
// and tells this Arietta what to do. The music is played here, by this Arietta, to whatever
// output is chosen (a network player too: the phone is the remote, as with a streaming
// service's app).
//
// - **Off unless the listener switches it on.** On, it answers at the program's one door on
//   the network (lan_door.h; the port a network player comes to as well).
// - **A phone must be let in once**: it shows a field, the listener types the six figures
//   this Arietta shows under Settings, and the phone keeps a key from then on. Five wrong
//   tries and no more are taken for a minute. Keys can all be taken back ("forget the phones").
//   Of a key only its hash is kept here.
// - **Only from the listener's own network**: who comes from an address that is not a local
//   one is turned away.
// - What may be asked is what the page needs and no more: what plays and its words, the queue,
//   the lists of the library and its playlists by their numbers, the pictures; play, pause,
//   jump, volume, which output, the rating of what plays. No file can be named, nothing else
//   can be changed in the library, no setting but the output.
// - **Or the phone's camera**: the page's address with the figures behind it (`#pair=`, which a
//   browser never sends anywhere) as a QR code (engine/qr_code.h) under Settings; the page lets
//   the phone in with them as it opens. The same as typing them: they are on the same screen.
// - The page can be put on the phone's home screen as an app of its own (a web app's manifest
//   and Arietta's icon drawn for it).
// - Plain HTTP: it is the listener's own network, and a phone's browser takes no certificate
//   a program makes for itself without questions that teach nobody anything.
//
// The page itself is three files in src/app/web, built in.
#include <atomic>
#include <functional>
#include <memory>
#include <mutex>

#include <QDateTime>
#include <QJsonObject>
#include <QObject>
#include <QStringList>

#include "engine/lan_door.h"

class Playback;
class LibraryStore;

class Remote : public QObject {
	Q_OBJECT
	Q_PROPERTY(bool on READ on WRITE setOn NOTIFY changed)
	Q_PROPERTY(QStringList addresses READ addresses NOTIFY changed)     // what to type into the phone: "http://192.168.1.5:19870"
	Q_PROPERTY(QString code READ code NOTIFY changed)                   // "483 920"
	Q_PROPERTY(int phones READ phones NOTIFY changed)                   // how many have a key
	Q_PROPERTY(QString problem READ problem NOTIFY changed)
	Q_PROPERTY(QString pairAddress READ pairAddress NOTIFY changed)     // the first address with the figures behind it, for the camera
	Q_PROPERTY(QStringList qr READ qr NOTIFY changed)                   // that as a QR code: a row of "1" (dark) and "0" each
public:
	// `covers`: a folder for the small copies of the albums' pictures. `allowed`: false for a
	// program that must not open anything on the network (a picture of the app).
	Remote(Playback* playback, LibraryStore* library, QString covers, uint16_t port, bool only_here = false, bool allowed = true, QObject* parent = nullptr);
	~Remote() override;

	bool on() const { return on_; }
	void setOn(bool on);
	QStringList addresses() const;
	// The address a phone reaches first, those of virtual networks behind it.
	static std::vector<std::string> in_order(std::vector<std::string> addresses, const std::string& outward);
	QString code() const;
	int phones() const;
	QString problem() const { return problem_; }
	QString pairAddress() const;
	QStringList qr() const;
	// Arietta's icon on its night as a PNG of that size, for a phone's home screen.
	static QByteArray icon(int size);
	uint16_t port() const { return door_ ? door_->port() : 0; }
	// Other figures (and whoever was shut out for wrong ones may try again).
	Q_INVOKABLE void newCode();
	// How long five wrong tries shut the door for (a minute; tests make it shorter).
	void setShutSeconds(int seconds) { shut_seconds_ = seconds; }
	Q_INVOKABLE void forgetPhones();
	// Figures of the test's own choosing; taken only where the page answers to this computer alone.
	void setFiguresForTests(const QString& figures) {
		if (only_here_ && figures.size() == 6) code_ = figures;
	}

signals:
	void changed();

private:
	struct Reply {
		int status = 200;
		QByteArray body;
		QByteArray type = "application/json; charset=utf-8";
	};
	void take(arietta::net::Stream& connection, const arietta::HttpRequest& request);        // on a thread of the door's
	Reply in_the_window(std::function<Reply()> work);       // has the window's thread do it, and waits
	Reply pair(const QJsonObject& asked, const QString& from);
	Reply state() const;
	Reply queue() const;
	Reply act(const QJsonObject& asked);
	Reply lists(const QString& what, const QMap<QString, QString>& with);
	bool has_key(const QByteArray& key) const;
	void open_door();
	void close_door();
	void keep();

	Playback* playback_;
	LibraryStore* library_;
	QString covers_;
	uint16_t port_;
	bool only_here_, allowed_;
	bool on_ = false;
	QString problem_;
	std::shared_ptr<arietta::LanDoor> door_;
	std::shared_ptr<void> at_the_door_;
	std::atomic<bool> closing_{false};
	// Letting phones in.
	QString code_;
	int wrong_ = 0;                // wrong tries since the door was last shut for a minute
	int shut_seconds_ = 60;
	int shut_ = 0;                 // times it was shut for these figures; at kShutForGood, until other figures are asked for
	QDateTime shut_until_;
	mutable std::mutex mutex_;         // for the keys, which the door's threads look at
	QList<QByteArray> keys_;           // hashes
	int queue_changes_ = 0;
	int lyrics_changes_ = 0;
};
