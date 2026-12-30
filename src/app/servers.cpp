// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/servers.h"

#include <QDirIterator>
#include <QThreadPool>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMutexLocker>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QRunnable>
#include <QSaveFile>
#include <QHash>
#include <QHostAddress>
#include <QSet>
#include <QSslError>
#include <QSysInfo>
#include <QTcpSocket>
#include <QTimeZone>
#include <QTimer>
#include <QUrl>
#include <QUrlQuery>
#include <algorithm>
#include <cmath>

#include "app/playback.h"
#include "app/web_agent.h"
#include "engine/server_track.h"
#include "engine/session.h"

using arietta::QueueItem;

namespace {

constexpr int kWait = 30000;                 // for an answer
constexpr int kMostAlbums = 100000;          // listed of one server
constexpr const char* kApiVersion = "1.16.1";
const QStringList kTrackRoles{"key", "title", "artist", "album", "albumKey", "number", "disc", "seconds", "kind", "picture"};

QString text(const std::string& s) { return QString::fromStdString(s); }

QString random_hex(int bytes) {
	QByteArray b(bytes, '\0');
	for (char& c : b) c = (char)QRandomGenerator::system()->bounded(256);
	return QString::fromLatin1(b.toHex());
}

QString md5_hex(const QString& s) { return QString::fromLatin1(QCryptographicHash::hash(s.toUtf8(), QCryptographicHash::Md5).toHex()); }

// A value of an answer as text, whatever it was sent as; plain, trimmed, of sensible length.
// (Some servers' ids are numbers. One that no whole number holds is no id: made into one it would be undefined.)
QString string_of(const QJsonValue& v, int longest = 500) {
	QString s = v.isString() ? v.toString() : v.isDouble() && std::fabs(v.toDouble()) < 9e15 ? QString::number((qint64)v.toDouble()) : QString();
	return s.simplified().left(longest);
}
double number_of(const QJsonValue& v) {
	const double d = v.isDouble() ? v.toDouble() : v.isString() ? v.toString().toDouble() : 0.0;
	return d > 0 && d < 1e9 ? d : 0.0;
}
// A list of the answer: an array, or (as some servers send one entry) the entry by itself.
QJsonArray list_of(const QJsonValue& v) {
	if (v.isArray()) return v.toArray();
	if (v.isObject()) return QJsonArray{v};
	return {};
}

// What a Subsonic server says it is (the OpenSubsonic answers' "type": "navidrome", "gonic"), as
// its makers write it; nothing where it says nothing, or nothing that could be a name.
QString product_of(const QJsonObject& answer) {
	const QString type = answer.value(QStringLiteral("type")).toString().trimmed();
	if (type.isEmpty() || type.size() > 40) return {};
	static const QHash<QString, QString> known{
	    {QStringLiteral("navidrome"), QStringLiteral("Navidrome")}, {QStringLiteral("gonic"), QStringLiteral("Gonic")},
	    {QStringLiteral("ampache"), QStringLiteral("Ampache")}, {QStringLiteral("airsonic"), QStringLiteral("Airsonic")},
	    {QStringLiteral("airsonic-advanced"), QStringLiteral("Airsonic-Advanced")}, {QStringLiteral("lms"), QStringLiteral("LMS")},
	    {QStringLiteral("funkwhale"), QStringLiteral("Funkwhale")}, {QStringLiteral("supysonic"), QStringLiteral("Supysonic")},
	    {QStringLiteral("subsonic"), QStringLiteral("Subsonic")}};
	const auto it = known.find(type.toLower());
	if (it != known.end()) return *it;
	static const QRegularExpression plain(QStringLiteral("^[A-Za-z0-9][A-Za-z0-9 ._-]*$"));
	if (!plain.match(type).hasMatch()) return {};
	return type.left(1).toUpper() + type.mid(1);
}

// Whether a Jellyfin server's name is one nobody gave it: the computer's name, which is what it
// has unless its keeper names it otherwise (inside a container a number such as "29606e43155a").
bool machine_made(const QString& name, const QString& host) {
	static const QRegularExpression number(QStringLiteral("^[0-9a-fA-F-]{8,}$"));
	if (number.match(name).hasMatch()) return true;
	if (name.compare(QSysInfo::machineHostName(), Qt::CaseInsensitive) == 0) return true;
	return host.compare(name, Qt::CaseInsensitive) == 0 || host.startsWith(name + QLatin1Char('.'), Qt::CaseInsensitive);
}

// What a server's error means to the listener.
QString words_for(const QJsonObject& answer) {
	const QJsonObject e = answer.value(QStringLiteral("error")).toObject();
	const int code = e.value(QStringLiteral("code")).toInt(-1);
	const QString message = string_of(e.value(QStringLiteral("message")), 200);
	switch (code) {
	case 40: return Servers::tr("The server does not know that name with that password.");
	case 41: return Servers::tr("The server takes no tokens for passwords.");
	case 50: return Servers::tr("The server does not let this name do that.");
	case 70: return Servers::tr("The server does not have that (any more).");
	default: break;
	}
	return message.isEmpty() ? Servers::tr("The server said no.") : Servers::tr("The server said: %1").arg(message);
}

// Reads a reply that ended: the answer's "subsonic-response", or the reason why there is none.
bool answer_of(QNetworkReply* reply, const WebBody& body, QJsonObject& out, QString& why) {
	const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
	if (body.too_long) {
		why = Servers::tr("What it answered was far too long for a music server.");
		return false;
	}
	if ((reply->error() != QNetworkReply::NoError && status == 0) || web_broke_off(reply)) {
		why = Servers::tr("The server could not be reached (%1).").arg(reply->errorString());
		return false;
	}
	const QJsonObject whole = QJsonDocument::fromJson(body.bytes).object();
	if (!whole.contains(QStringLiteral("subsonic-response"))) {
		why = status != 200 ? Servers::tr("That is no server of the kind, or not at that address (it answered %1).").arg(status)
		                    : Servers::tr("That is no server of the kind, or not at that address.");
		return false;
	}
	out = whole.value(QStringLiteral("subsonic-response")).toObject();
	if (out.value(QStringLiteral("status")).toString() != QStringLiteral("ok")) {
		why = words_for(out);
		return false;
	}
	return true;
}

QNetworkRequest request_of(const QString& address) {
	QNetworkRequest r = web_request(QUrl(address));
	r.setTransferTimeout(kWait);
	return r;
}

const QString kJellyfin = QStringLiteral("jellyfin");

// An address as it may be seen: without the name and password some proxies are signed in to with.
QString shown_address(const QString& address) { return QUrl(address).toString(QUrl::RemoveUserInfo); }

// Reads what a Jellyfin server answered: a JSON object (or nothing, for what only changes
// something there), or the reason why not. `signing_in`: a refusal means the name and password.
bool jellyfin_answer(QNetworkReply* reply, const WebBody& body, QJsonObject& out, QString& why, bool signing_in = false) {
	const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
	if (body.too_long) {
		why = Servers::tr("What it answered was far too long for a music server.");
		return false;
	}
	if (status == 0 || web_broke_off(reply)) {
		why = Servers::tr("The server could not be reached (%1).").arg(reply->errorString());
		return false;
	}
	if (status == 401) {
		why = signing_in ? Servers::tr("The server does not know that name with that password.")
		                 : Servers::tr("The server no longer lets Arietta in: add it again, with the same address, your name and your password.");
		return false;
	}
	if (status == 403) {
		why = Servers::tr("The server does not let this name do that.");
		return false;
	}
	if (status == 404) {
		why = Servers::tr("The server does not have that (any more).");
		return false;
	}
	const QByteArray& bytes = body.bytes;
	if (status < 200 || status >= 300) {
		why = Servers::tr("That is no server of the kind, or not at that address (it answered %1).").arg(status);
		return false;
	}
	out = {};
	if (bytes.trimmed().isEmpty()) return true;
	const QJsonDocument doc = QJsonDocument::fromJson(bytes);
	if (!doc.isObject()) {
		why = Servers::tr("That is no server of the kind, or not at that address.");
		return false;
	}
	out = doc.object();
	return true;
}

// A picture kept for a week or more (or whose time is of a clock set wrong) is asked for again.
bool old_picture(const QFileInfo& file) {
	const qint64 days = file.lastModified().daysTo(QDateTime::currentDateTime());
	return days >= 7 || days < -1;
}

// Jellyfin counts time in ticks of 100 ns.
double seconds_of_ticks(const QJsonValue& v) {
	const double t = v.isDouble() ? v.toDouble() : 0.0;
	return t > 0 && t < 1e16 ? t / 1e7 : 0.0;
}
// A Jellyfin item's picture: its own, or (for a song) its album's.
QString jellyfin_picture(const QJsonObject& o) {
	// With the picture's tag behind it, which is another once the picture is.
	const QString own = string_of(o.value(QStringLiteral("ImageTags")).toObject().value(QStringLiteral("Primary")), 100), album = string_of(o.value(QStringLiteral("AlbumPrimaryImageTag")), 100);
	if (!own.isEmpty()) return string_of(o.value(QStringLiteral("Id")), 200) + QLatin1Char(';') + own;
	if (!album.isEmpty()) return string_of(o.value(QStringLiteral("AlbumId")), 200) + QLatin1Char(';') + album;
	return {};
}
QString jellyfin_names(const QJsonValue& v) {
	QStringList names;
	for (const QJsonValue& n : list_of(v)) {
		const QString name = string_of(n.isObject() ? n.toObject().value(QStringLiteral("Name")) : n);
		if (!name.isEmpty() && !names.contains(name)) names << name;
	}
	return names.join(QStringLiteral(", ")).left(500);
}

// What a client of TLS says first (RFC 5246, 7.4.1.2) to an address: TLS 1.2 at most, with the ciphers
// in common use. A server that wants other versions or ciphers says so in TLS as well (an alert).
QByteArray tls_hello(const QUrl& url) {
	const auto two = [](qsizetype n) { return QByteArray(1, (char)(n >> 8)) + QByteArray(1, (char)n); };
	const auto counted = [&two](const QByteArray& what) { return two(what.size()) + what; };
	const QByteArray name = url.host(QUrl::FullyEncoded).toLatin1();
	QByteArray more;
	if (QHostAddress(url.host()).isNull()) more += two(0) + counted(counted('\0' + counted(name)));       // server_name
	more += two(10) + counted(counted(QByteArray::fromHex("001d00170018")));                               // supported_groups
	more += two(11) + counted(QByteArray::fromHex("0100"));                                                // ec_point_formats
	more += two(13) + counted(counted(QByteArray::fromHex("04030503060308040805080604010501060102030201")));   // signature_algorithms
	QByteArray hello = QByteArray::fromHex("0303") + QByteArray::fromHex(random_hex(32).toLatin1()) + '\0';
	hello += counted(QByteArray::fromHex("c02bc02fc02cc030cca9cca8c009c013c00ac014009c009d002f0035000a")) + QByteArray::fromHex("0100") + counted(more);
	return QByteArray::fromHex("160301") + counted(QByteArray::fromHex("0100") + counted(hello));
}

// Whether a server speaks TLS, by the first byte it answers to that with: a message of TLS (its part
// of the handshake, or an alert: no such version, no such name), or anything else. `then` is told
// once, false where nothing comes; not at all once `whose` has gone.
void ask_for_tls(QObject* whose, const QUrl& url, int ms, std::function<void(bool)> then) {
	auto* socket = new QTcpSocket(whose);
	auto* limit = new QTimer(socket);
	const auto said = [socket, limit, then = std::move(then)](bool tls) {
		limit->stop();
		socket->disconnect();
		socket->abort();
		socket->deleteLater();
		then(tls);
	};
	QObject::connect(socket, &QTcpSocket::connected, socket, [socket, url] { socket->write(tls_hello(url)); });
	QObject::connect(socket, &QTcpSocket::readyRead, socket, [socket, said] {
		const QByteArray first = socket->peek(1);
		if (!first.isEmpty()) said(first[0] == '\x15' || first[0] == '\x16');
	});
	QObject::connect(socket, &QTcpSocket::errorOccurred, socket, [said] { said(false); });
	QObject::connect(limit, &QTimer::timeout, socket, [said] { said(false); });
	limit->setSingleShot(true);
	limit->start(ms);
	socket->connectToHost(url.host(), (quint16)url.port(443));
}

}  // namespace

Servers::Servers(Playback* playback, const QString& pictures, QObject* parent) : QObject(parent), playback_(playback), pictures_(pictures) {
	load();
	tidy_pictures();
	arietta::set_server_addresses([this](const std::string& key, const std::string& item) { return stream_address(key, item); });
	playback_->alsoWhenListened(this, [this](const arietta::Listened& what) { listened(what); });
}

Servers::~Servers() {
	arietta::set_server_addresses(nullptr);
	playback_->alsoWhenListened(this, {});
	for (const QPointer<QNetworkReply>& r : asking_)
		if (r) r->abort();
	// The song that was heard as the program ended, and a server forgotten a moment before: the play
	// and the sign-out are given two seconds to get there, or the server never counts the one and the
	// token the other ends stays good.
	const auto waiting = [&] { return std::any_of(leaving_.begin(), leaving_.end(), [](const QPointer<QNetworkReply>& r) { return r && r->isRunning(); }); };
	if (waiting()) {
		QEventLoop loop;
		QTimer::singleShot(2000, &loop, &QEventLoop::quit);
		QTimer look;                       // (one that ends may bring another: a play to an older Jellyfin)
		connect(&look, &QTimer::timeout, &loop, [&] { if (!waiting()) loop.quit(); });
		look.start(20);
		loop.exec();
	}
}

void Servers::load() {
	QVector<Server> found;
	for (const QVariant& v : playback_->setting(QStringLiteral("servers"), QVariantList()).toList()) {
		const QVariantMap m = v.toMap();
		Server s;
		s.key = m.value(QStringLiteral("key")).toString();
		s.own_name = m.value(QStringLiteral("ownName")).toString().simplified().left(60);
		s.product = m.value(QStringLiteral("product")).toString().simplified().left(40);
		s.server_name = m.value(QStringLiteral("serverName")).toString().simplified().left(60);
		s.server_id = m.value(QStringLiteral("serverId")).toString().left(100);
		s.address = m.value(QStringLiteral("address")).toString();
		s.user = m.value(QStringLiteral("user")).toString();
		s.salt = m.value(QStringLiteral("salt")).toString();
		s.token = m.value(QStringLiteral("token")).toString();
		s.password = m.value(QStringLiteral("password")).toString();
		s.kind = m.value(QStringLiteral("kind")).toString() == kJellyfin ? kJellyfin : QString();
		s.user_id = m.value(QStringLiteral("userId")).toString();
		s.device = m.value(QStringLiteral("device")).toString();
		// Kept before servers were named so (2026-12-09): the name was the address's host or what
		// Jellyfin calls itself, and nobody could change it.
		if (!m.contains(QStringLiteral("product")) && s.kind == kJellyfin) s.server_name = m.value(QStringLiteral("name")).toString().simplified().left(60);
		s.name = name_of(s);
		const QUrl url(s.address);
		if (s.key.isEmpty() || !url.isValid() || (url.scheme() != QStringLiteral("http") && url.scheme() != QStringLiteral("https"))) continue;
		if (s.token.isEmpty() && s.password.isEmpty()) continue;
		if (s.kind == kJellyfin && (s.token.isEmpty() || s.user_id.isEmpty() || s.device.isEmpty())) continue;
		found.push_back(s);
	}
	{
		QMutexLocker lock(&mutex_);
		servers_ = found;
	}
	QVector<QVariantList> rows;
	for (const Server& s : found) rows.push_back({s.key, s.name, shown_address(s.address), s.user});
	kept_.update(rows);
}

void Servers::keep() {
	QVariantList list;
	QVector<QVariantList> rows;
	{
		QMutexLocker lock(&mutex_);
		for (const Server& s : servers_) {
			QVariantMap m{{QStringLiteral("key"), s.key}, {QStringLiteral("name"), s.name}, {QStringLiteral("address"), s.address}, {QStringLiteral("user"), s.user},
			              {QStringLiteral("product"), s.product}};
			if (!s.own_name.isEmpty()) m.insert(QStringLiteral("ownName"), s.own_name);
			if (!s.server_name.isEmpty()) m.insert(QStringLiteral("serverName"), s.server_name);
			if (!s.server_id.isEmpty()) m.insert(QStringLiteral("serverId"), s.server_id);
			if (s.kind == kJellyfin) {
				m.insert(QStringLiteral("kind"), s.kind);
				m.insert(QStringLiteral("token"), s.token);
				m.insert(QStringLiteral("userId"), s.user_id);
				m.insert(QStringLiteral("device"), s.device);
			} else if (!s.token.isEmpty()) {
				m.insert(QStringLiteral("salt"), s.salt);
				m.insert(QStringLiteral("token"), s.token);
			} else {
				m.insert(QStringLiteral("password"), s.password);
			}
			list.push_back(m);
			rows.push_back({s.key, s.name, shown_address(s.address), s.user});
		}
	}
	playback_->setSetting(QStringLiteral("servers"), list);
	kept_.update(rows);
}

const Servers::Server* Servers::find(const QString& key) const {
	for (const Server& s : servers_)
		if (s.key == key) return &s;
	return nullptr;
}

QString Servers::name_of(const Server& s) {
	if (!s.own_name.isEmpty()) return s.own_name;
	const QString host = QUrl(s.address).host();
	if (!s.server_name.isEmpty() && !machine_made(s.server_name, host)) return s.server_name;
	const bool here = host == QStringLiteral("localhost") || QHostAddress(host).isLoopback();
	const QString product = !s.product.isEmpty() ? s.product : s.kind == kJellyfin ? QStringLiteral("Jellyfin") : QString();
	if (product.isEmpty()) return here ? tr("A server on this computer") : tr("A server on %1").arg(host);
	return here ? tr("%1 on this computer").arg(product) : tr("%1 on %2").arg(product, host);
}

void Servers::rename(const QString& key, const QString& name) {
	{
		QMutexLocker lock(&mutex_);
		Server* s = nullptr;
		for (Server& one : servers_)
			if (one.key == key) s = &one;
		if (!s) return;
		s->own_name = name.simplified().left(60);
		s->name = name_of(*s);
	}
	keep();
	emit changed();
}

void Servers::learn_product(const QString& key, const QJsonObject& answer) {
	const QString product = product_of(answer);
	{
		QMutexLocker lock(&mutex_);
		Server* s = nullptr;
		for (Server& one : servers_)
			if (one.key == key) s = &one;
		if (!s || product.isEmpty() || s->product == product) return;
		s->product = product;
		s->name = name_of(*s);
	}
	keep();
	emit changed();
}

QString Servers::shownName() const {
	QMutexLocker lock(&mutex_);
	const Server* s = find(shown_);
	return s ? s->name : QString();
}

QString Servers::query_of(const Server& s) {
	QUrlQuery q;
	q.addQueryItem(QStringLiteral("u"), QString::fromLatin1(QUrl::toPercentEncoding(s.user)));      // (a "+" left as it is arrives as a space)
	if (!s.token.isEmpty()) {
		q.addQueryItem(QStringLiteral("t"), s.token);
		q.addQueryItem(QStringLiteral("s"), s.salt);
	} else {
		q.addQueryItem(QStringLiteral("p"), s.password);            // ("enc:" and its hex)
	}
	q.addQueryItem(QStringLiteral("v"), QString::fromLatin1(kApiVersion));
	q.addQueryItem(QStringLiteral("c"), QStringLiteral("Arietta"));
	return q.toString(QUrl::FullyEncoded);
}

QString Servers::address_of(const Server& s, const QString& method, const QList<std::pair<QString, QString>>& more) const {
	QUrlQuery q;
	for (const auto& [name, value] : more) q.addQueryItem(name, QString::fromLatin1(QUrl::toPercentEncoding(value)));
	const QString extra = q.toString(QUrl::FullyEncoded);
	return s.address + QStringLiteral("/rest/") + method + QStringLiteral(".view?") + query_of(s) + (extra.isEmpty() ? QString() : QStringLiteral("&") + extra);
}

std::string Servers::stream_address(const std::string& key, const std::string& item) const {
	QMutexLocker lock(&mutex_);
	const Server* s = find(text(key));
	if (!s) return {};
	if (s->kind == kJellyfin)
		// The file as it is on the server (`static`); the token in the address, since the decoder sets
		// no headers: `ApiKey` as Jellyfin takes it today, `api_key` as servers before it did.
		return jellyfin_address(*s, QStringLiteral("/Audio/") + QString::fromLatin1(QUrl::toPercentEncoding(text(item))) + QStringLiteral("/stream"),
		                        {{QStringLiteral("static"), QStringLiteral("true")}, {QStringLiteral("ApiKey"), s->token}, {QStringLiteral("api_key"), s->token}})
		    .toStdString();
	return address_of(*s, QStringLiteral("stream"), {{QStringLiteral("id"), text(item)}, {QStringLiteral("format"), QStringLiteral("raw")}}).toStdString();
}

QString Servers::picture_address(const QString& key, const QString& id, int size) const {
	QMutexLocker lock(&mutex_);
	const Server* s = find(key);
	if (!s || id.isEmpty()) return {};
	if (s->kind == kJellyfin)
		return jellyfin_address(*s, QStringLiteral("/Items/") + QString::fromLatin1(QUrl::toPercentEncoding(id.section(QLatin1Char(';'), 0, 0))) + QStringLiteral("/Images/Primary"),
		                        {{QStringLiteral("maxWidth"), QString::number(size)}, {QStringLiteral("maxHeight"), QString::number(size)}, {QStringLiteral("quality"), QStringLiteral("90")},
		                         {QStringLiteral("ApiKey"), s->token}});
	return address_of(*s, QStringLiteral("getCoverArt"), {{QStringLiteral("id"), id}, {QStringLiteral("size"), QString::number(size)}});
}

QString Servers::jellyfin_address(const Server& s, const QString& path, const QList<std::pair<QString, QString>>& more) {
	QUrlQuery q;
	for (const auto& [name, value] : more) q.addQueryItem(name, QString::fromLatin1(QUrl::toPercentEncoding(value)));
	const QString query = q.toString(QUrl::FullyEncoded);
	return s.address + path + (query.isEmpty() ? QString() : QStringLiteral("?") + query);
}

QNetworkRequest Servers::jellyfin_request(const Server& s, const QString& address) {
	QNetworkRequest r = request_of(address);
	// What Arietta is to the server, as its "MediaBrowser" way has it: nothing about the computer
	// or the listener, and an id of its own making for this Arietta.
	QByteArray who = "MediaBrowser Client=\"Arietta\", Device=\"Arietta\", DeviceId=\"" + s.device.toLatin1() + "\", Version=\"" ARIETTA_VERSION "\"";
	if (!s.token.isEmpty()) who += ", Token=\"" + s.token.toLatin1() + "\"";
	r.setRawHeader("Authorization", who);
	r.setRawHeader("Accept", "application/json");
	return r;
}

bool Servers::jellyfin_shown() const {
	QMutexLocker lock(&mutex_);
	const Server* s = find(shown_);
	return s && s->kind == kJellyfin;
}

// Pictures nobody has looked at for long, and those of servers forgotten since: one looked at is fetched anew
// after a week (old_picture), and so is never as old as this.
void Servers::tidy_pictures() const {
	if (pictures_.isEmpty()) return;
	QThreadPool::globalInstance()->start([folder = pictures_] {
		const QDateTime before = QDateTime::currentDateTimeUtc().addDays(-90);
		QDirIterator files(folder, QDir::Files);
		static const QRegularExpression ours(QStringLiteral("^[0-9a-f]{40}$"));
		while (files.hasNext()) {
			files.next();
			if (ours.match(files.fileName()).hasMatch() && files.fileInfo().lastModified() < before) QFile::remove(files.filePath());
		}
	});
}

QString Servers::picture_file(const QString& key, const QString& id, int size) const {
	if (pictures_.isEmpty() || id.isEmpty()) return {};
	const QByteArray name = QCryptographicHash::hash((key + QLatin1Char('/') + id + QLatin1Char('/') + QString::number(size)).toUtf8(), QCryptographicHash::Sha1).toHex();
	return pictures_ + QLatin1Char('/') + QString::fromLatin1(name);
}

QString Servers::picture(const QString& id) const {
	if (id.isEmpty() || shown_.isEmpty()) return {};
	return QStringLiteral("image://server/") + shown_ + QLatin1Char('/') + QString::fromLatin1(QUrl::toPercentEncoding(id));
}

void Servers::say(const QString& words, bool failed) {
	said_ = words;
	failed_ = failed;
	emit changed();
}

void Servers::add(const QString& given, const QString& user, const QString& password) {
	if (adding_) return;
	QString address = given.trimmed();
	// Without a way named, HTTPS is tried first (see probe()).
	const bool way_named = address.contains(QStringLiteral("://"));
	if (!way_named) address.prepend(QStringLiteral("https://"));
	QUrl url(address);
	if (!url.isValid() || (url.scheme() != QStringLiteral("http") && url.scheme() != QStringLiteral("https")) || url.host().isEmpty()) {
		say(tr("That is not the address of a server: it is written like http://192.168.1.10:4533 or https://music.example.org."), true);
		return;
	}
	if (user.trimmed().isEmpty()) {
		say(tr("A server needs the name you are known there by, and your password there if you have one."), true);
		return;
	}
	url.setQuery(QString());
	url.setFragment(QString());
	address = url.toString(QUrl::FullyEncoded);
	while (address.endsWith(QLatin1Char('/'))) address.chop(1);

	Server s;
	s.key = random_hex(4);
	s.address = address;
	s.user = user.trimmed();
	adding_ = true;
	s.name = name_of(s);
	say(tr("Asking %1.").arg(url.host()), false);
	probe(s, password, way_named ? Way::AsTyped : Way::HttpsFirst);
}

// Which kind of server: Jellyfin says so to anybody who asks, before a name or password goes to it.
// The same question settles where the server is asked from then on: where the address was typed
// without a way, by HTTPS only: where nothing of TLS comes from there, it is said that the server
// offers no encryption, and that http:// has to be typed to go without (the owner's decision of
// 2026-12-24: until then plain HTTP was gone on with by itself). A server that sends the question on to
// HTTPS is kept at the address where it ended. Nothing that names the listener goes to an address less
// safe than what was typed.
void Servers::probe(Server s, const QString& password, Way way) {
	static const QString kInfo = QStringLiteral("/System/Info/Public");
	QNetworkRequest question = request_of(s.address + kInfo);
	question.setTransferTimeout(wait_);
	// Over a connection of its own: on one kept from a moment before (the server added again after a
	// wrong password) Qt does not say again what is noted below.
	auto* net = new QNetworkAccessManager(this);
	QNetworkReply* info = net->get(question);
	const auto body = web_read(info, 1 << 20);
	// Whether HTTPS is spoken there, whatever came of the question. An answer missing for want of a
	// certificate that is trusted, or since the server closed the connection over it, looks like that
	// of a server without HTTPS (no status; the same error, even), and is none: gone on by plain HTTP,
	// the name and token (and the password, asked for in the clear) went to whoever answered.
	struct Https {
		bool spoken = false;
		QString distrusted;              // what is wrong with its certificate
	};
	const auto https = std::make_shared<Https>();
#if QT_CONFIG(ssl)
	connect(info, &QNetworkReply::encrypted, info, [https] { https->spoken = true; });
	connect(info, &QNetworkReply::sslErrors, info, [https](const QList<QSslError>& wrong) {
		https->spoken = true;
		https->distrusted = wrong.isEmpty() ? QStringLiteral("?") : wrong.first().errorString();
	});
#endif
	connect(info, &QNetworkReply::finished, this, [this, net, info, body, s, password, way, https]() mutable {
		net->deleteLater();                   // and `info` with it
		const int status = info->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
		if (!https->distrusted.isEmpty()) {
			adding_ = false;
			QString words = tr("The server's certificate is not trusted (%1), so your name and password were not sent to it.").arg(https->distrusted);
			if (s.address.startsWith(QStringLiteral("https://"))) words += QLatin1Char(' ') + tr("To ask it without encryption, type http:// in front of its address.");
			say(words, true);
			return;
		}
		if (status == 0 && way == Way::HttpsFirst && !https->spoken) {
			// A server that speaks plain HTTP refuses the hello. So does one of HTTPS that ends it before
			// its certificate is looked at (older versions of TLS only, a certificate asked of the
			// listener), of which Qt says nothing else: what it is, the first byte it answers with tells.
			ask_for_tls(this, QUrl(s.address), std::min(wait_, 10000), [this, s, password](bool tls) mutable {
				if (tls) {                    // asked on by HTTPS, which says why it cannot be reached
					ping_subsonic(s, password);
					return;
				}
				s.address.replace(0, 5, QStringLiteral("http"));
				probe(s, password, Way::LookOnly);
			});
			return;
		}
		const QUrl ended = info->url();
		if (status != 0 && ended.scheme() == QStringLiteral("https") && s.address.startsWith(QStringLiteral("http://"))) {
			// Sent on to HTTPS: asked there from now on, at the place the question was sent to.
			QUrl there = ended;
			QString path = there.path();
			if (path.endsWith(kInfo)) path.chop(kInfo.size());
			else path = QUrl(s.address).path();
			there.setPath(path);
			there.setQuery(QString());
			there.setFragment(QString());
			s.address = there.toString(QUrl::FullyEncoded);
			while (s.address.endsWith(QLatin1Char('/'))) s.address.chop(1);
			s.name = name_of(s);
		}
		if (way == Way::LookOnly && s.address.startsWith(QStringLiteral("http://"))) {
			adding_ = false;
			if (status == 0) say(tr("The server could not be reached (%1).").arg(info->errorString()), true);
			else say(tr("The server does not offer encryption (HTTPS), so your name and password were not sent to it.") + QLatin1Char(' ') + tr("To ask it without encryption, type http:// in front of its address."), true);
			return;
		}
		const QJsonObject o = status == 200 ? QJsonDocument::fromJson(body->bytes).object() : QJsonObject();
		if (o.value(QStringLiteral("ProductName")).toString().contains(QStringLiteral("Jellyfin")) && !o.value(QStringLiteral("Id")).toString().isEmpty()) {
			s.server_name = string_of(o.value(QStringLiteral("ServerName")), 60);
			s.server_id = string_of(o.value(QStringLiteral("Id")), 100);
			s.product = QStringLiteral("Jellyfin");
			sign_in_jellyfin(s, password);
			return;
		}
		ping_subsonic(s, password);
	});
}

void Servers::ping_subsonic(Server s, const QString& password) {
	s.salt = !fixed_salt_.isEmpty() ? fixed_salt_ : random_hex(8);
	s.token = md5_hex(password + s.salt);
	// The token first; a server that takes none is asked again with the password.
	const auto ping = [this](const Server& s, auto again) -> void {
		QNetworkRequest question = request_of(address_of(s, QStringLiteral("ping"), {{QStringLiteral("f"), QStringLiteral("json")}}));
		question.setTransferTimeout(wait_);
		QNetworkReply* reply = net_.get(question);
		const auto body = web_read(reply, 1 << 20);
		connect(reply, &QNetworkReply::finished, this, [this, reply, body, s, again] {
			reply->deleteLater();
			QJsonObject answer;
			QString why;
			if (!answer_of(reply, *body, answer, why)) {
				const int code = answer.value(QStringLiteral("error")).toObject().value(QStringLiteral("code")).toInt();
				if (code == 41 && !s.token.isEmpty()) {
					again(s);
					return;
				}
				adding_ = false;
				say(why, true);
				return;
			}
			adding_ = false;
			Server kept = s;
			kept.product = product_of(answer);
			kept_now(kept);
		});
	};
	const QString given_password = password;
	ping(s, [this, ping, given_password](Server s) {
		s.token.clear();
		s.salt.clear();
		s.password = QStringLiteral("enc:") + QString::fromLatin1(given_password.toUtf8().toHex());
		ping(s, [this](const Server&) {
			adding_ = false;
			say(tr("The server takes no tokens for passwords."), true);
		});
	});
}

void Servers::sign_in_jellyfin(Server s, const QString& password) {
	s.kind = kJellyfin;
	s.device = random_hex(8);
	QNetworkRequest r = jellyfin_request(s, s.address + QStringLiteral("/Users/AuthenticateByName"));
	r.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
	const QByteArray body = QJsonDocument(QJsonObject{{QStringLiteral("Username"), s.user}, {QStringLiteral("Pw"), password}}).toJson(QJsonDocument::Compact);
	QNetworkReply* reply = net_.post(r, body);
	const auto said = web_read(reply, 1 << 20);
	connect(reply, &QNetworkReply::finished, this, [this, reply, said, s]() mutable {
		reply->deleteLater();
		adding_ = false;
		QJsonObject answer;
		QString why;
		if (!jellyfin_answer(reply, *said, answer, why, true)) {
			say(why, true);
			return;
		}
		// Only what can go into a header and an address as it is.
		static const QRegularExpression plain(QStringLiteral("^[A-Za-z0-9._-]{1,200}$"));
		s.token = answer.value(QStringLiteral("AccessToken")).toString();
		s.user_id = answer.value(QStringLiteral("User")).toObject().value(QStringLiteral("Id")).toString();
		if (!plain.match(s.token).hasMatch() || !plain.match(s.user_id).hasMatch()) {
			say(tr("That is no server of the kind, or not at that address."), true);
			return;
		}
		kept_now(s);
	});
}

void Servers::sign_out(const Server& s) {
	if (s.kind != kJellyfin || s.token.isEmpty()) return;
	see_out(net_.post(jellyfin_request(s, s.address + QStringLiteral("/Sessions/Logout")), QByteArray()));
}

void Servers::see_out(QNetworkReply* reply) {
	web_read(reply, kLongestWord);
	connect(reply, &QNetworkReply::finished, reply, &QObject::deleteLater);
	leaving_.removeAll(nullptr);
	leaving_.push_back(reply);
}

void Servers::kept_now(Server kept) {
	Server replaced;
	{
		QMutexLocker lock(&mutex_);
		// The same name at the same address is the same server, with a new password; so is a
		// Jellyfin server of the same id at another of its addresses (it goes on at the new one).
		Server* same = nullptr;
		for (Server& old : servers_)
			if (!same && old.user.compare(kept.user, Qt::CaseInsensitive) == 0
			    && (old.address == kept.address || (!kept.server_id.isEmpty() && old.server_id == kept.server_id)))
				same = &old;
		if (same) {
			kept.key = same->key;
			kept.own_name = same->own_name;
			if (kept.product.isEmpty()) kept.product = same->product;
			replaced = *same;
		}
		kept.name = name_of(kept);
		if (same) *same = kept;
		else servers_.push_back(kept);
	}
	if (replaced.token != kept.token) sign_out(replaced);
	keep();
	show(kept.key);   // first: what is shown anew leaves no word of what was shown before
	if (replaced.key.isEmpty()) say(tr("%1 lets you in.").arg(kept.name), false);
	else say(tr("%1 is among your servers already, as %2. It is kept with the password given now.").arg(kept.name, kept.user), false);
}

void Servers::forget(const QString& key) {
	{
		QMutexLocker lock(&mutex_);
		if (const Server* s = find(key)) sign_out(*s);
		servers_.erase(std::remove_if(servers_.begin(), servers_.end(), [&](const Server& s) { return s.key == key; }), servers_.end());
	}
	keep();
	if (shown_ == key) {
		shown_.clear();
		view_.clear();
		history_.clear();
		albums_.reset({});
		artists_.reset({});
		tracks_.reset({});
		++generation_;
	}
	emit changed();
}

void Servers::ask(const QString& method, const QList<std::pair<QString, QString>>& more, std::function<void(const QJsonObject&)> then, bool order) {
	QString address;
	{
		QMutexLocker lock(&mutex_);
		const Server* s = find(shown_);
		if (!s) return;
		QList<std::pair<QString, QString>> all = more;
		all.push_back({QStringLiteral("f"), QStringLiteral("json")});
		address = address_of(*s, method, all);
	}
	send(request_of(address), false, [this, key = shown_, then = std::move(then)](const QJsonObject& answer) {
		learn_product(key, answer);
		then(answer);
	}, order);
}

void Servers::ask_jellyfin(const QString& path, QList<std::pair<QString, QString>> more, std::function<void(const QJsonObject&)> then, bool order) {
	QNetworkRequest request;
	{
		QMutexLocker lock(&mutex_);
		const Server* s = find(shown_);
		if (!s || s->kind != kJellyfin) return;
		more.push_back({QStringLiteral("userId"), s->user_id});
		request = jellyfin_request(*s, jellyfin_address(*s, path, more));
	}
	send(request, true, std::move(then), order);
}

void Servers::send(const QNetworkRequest& request, bool jellyfin, std::function<void(const QJsonObject&)> then, bool order) {
	QNetworkReply* reply = net_.get(request);
	const auto body = web_read(reply, kLargestAnswer);
	asking_.push_back(reply);
	if (asking_.size() == 1) emit changed();
	const int generation = generation_;
	connect(reply, &QNetworkReply::finished, this, [this, reply, body, then = std::move(then), generation, jellyfin, order, key = shown_] {
		reply->deleteLater();
		asking_.removeAll(reply);
		asking_.removeAll(nullptr);
		QJsonObject answer;
		QString why;
		const bool ok = jellyfin ? jellyfin_answer(reply, *body, answer, why) : answer_of(reply, *body, answer, why);
		// Late for the view it was asked for. An order to play or queue is carried out all the same, unless
		// the server was forgotten meanwhile.
		const auto kept = [&] {
			QMutexLocker lock(&mutex_);
			return find(key) != nullptr;
		};
		if (order ? !kept() : generation != generation_) {
			emit changed();
			return;
		}
		if (!ok) say(why, true);
		else then(answer);
		emit changed();
	});
}

void Servers::place(const QString& view, const QString& id, const QString& heading) {
	if (!view_.isEmpty() && (view == QStringLiteral("artist") || view == QStringLiteral("album")))
		history_.push_back({view_, view_id_, heading_});
	else
		history_.clear();
	view_ = view;
	view_id_ = id;
	heading_ = heading;
	heading_by_.clear();
	heading_picture_.clear();
	++generation_;
	said_.clear();
	failed_ = false;
	emit changed();
}

void Servers::show(const QString& key) {
	{
		QMutexLocker lock(&mutex_);
		if (!find(key)) return;
	}
	if (shown_ != key) {
		shown_ = key;
		view_.clear();
		history_.clear();
		// (What the other one has is not to be asked of this one, whose answer may take a while.)
		for (RowModel* rows : {&albums_, &artists_, &tracks_}) rows->reset({});
	}
	showAlbums();
}

void Servers::showAlbums() {
	if (shown_.isEmpty()) return;
	place(QStringLiteral("albums"), {}, {});
	loadAlbums(0, {}, generation_);
}

void Servers::tookAlbums(int offset, QVector<QVariantList> rows, const QVector<QVariantList>& more, qsizetype said, int generation) {
	if (offset == 0) listed_.clear();
	const qsizetype before = rows.size();
	for (const QVariantList& row : more) {
		const QString id = row.value(0).toString();
		if (listed_.contains(id)) continue;
		listed_.insert(id);
		rows.push_back(row);
	}
	// Shown as they come; the rest asked for while the first are looked at.
	if (offset == 0) albums_.reset(rows);
	else albums_.update(rows);
	// Whether there may be more is told by how many the server named, not by how many of them can be listed: an album
	// named twice, or without an id, is one of a full page. (A page with nothing new: a server that begins again each time.)
	if (said >= kAlbumsAtOnce && rows.size() > before && offset + kAlbumsAtOnce < kMostAlbums && generation == generation_) loadAlbums(offset + kAlbumsAtOnce, std::move(rows), generation);
}

void Servers::loadAlbums(int offset, QVector<QVariantList> rows, int generation) {
	if (jellyfin_shown()) {
		ask_jellyfin(QStringLiteral("/Items"),
		             {{QStringLiteral("includeItemTypes"), QStringLiteral("MusicAlbum")}, {QStringLiteral("recursive"), QStringLiteral("true")},
		              {QStringLiteral("sortBy"), QStringLiteral("SortName")}, {QStringLiteral("sortOrder"), QStringLiteral("Ascending")},
		              {QStringLiteral("startIndex"), QString::number(offset)}, {QStringLiteral("limit"), QString::number(kAlbumsAtOnce)},
		              {QStringLiteral("fields"), QStringLiteral("ChildCount")}},
		             [this, offset, rows = std::move(rows), generation](const QJsonObject& answer) mutable {
			             const QJsonValue list = answer.value(QStringLiteral("Items"));
			             tookAlbums(offset, std::move(rows), jellyfin_albums(list), list_of(list).size(), generation);
		             });
		return;
	}
	ask(QStringLiteral("getAlbumList2"),
	    {{QStringLiteral("type"), QStringLiteral("alphabeticalByName")}, {QStringLiteral("size"), QString::number(kAlbumsAtOnce)}, {QStringLiteral("offset"), QString::number(offset)}},
	    [this, offset, rows = std::move(rows), generation](const QJsonObject& answer) mutable {
		    const QJsonValue list = answer.value(QStringLiteral("albumList2")).toObject().value(QStringLiteral("album"));
		    tookAlbums(offset, std::move(rows), album_rows(list), list_of(list).size(), generation);
	    });
}

void Servers::showArtists() {
	if (shown_.isEmpty()) return;
	place(QStringLiteral("artists"), {}, {});
	if (jellyfin_shown()) {
		// ItemCounts: an artist's number of albums, which Jellyfin leaves out unless asked.
		ask_jellyfin(QStringLiteral("/Artists/AlbumArtists"), {{QStringLiteral("sortBy"), QStringLiteral("SortName")}, {QStringLiteral("sortOrder"), QStringLiteral("Ascending")}, {QStringLiteral("fields"), QStringLiteral("ItemCounts")}},
		             [this](const QJsonObject& answer) { artists_.reset(jellyfin_artists(answer.value(QStringLiteral("Items")))); });
		return;
	}
	ask(QStringLiteral("getArtists"), {}, [this](const QJsonObject& answer) {
		QVector<QVariantList> rows;
		for (const QJsonValue& index : list_of(answer.value(QStringLiteral("artists")).toObject().value(QStringLiteral("index"))))
			for (const QJsonValue& a : list_of(index.toObject().value(QStringLiteral("artist")))) {
				const QJsonObject o = a.toObject();
				const QString id = string_of(o.value(QStringLiteral("id")), 200);
				if (id.isEmpty()) continue;
				rows.push_back({id, string_of(o.value(QStringLiteral("name"))), (int)number_of(o.value(QStringLiteral("albumCount"))), string_of(o.value(QStringLiteral("coverArt")), 200)});
			}
		artists_.reset(rows);
	});
}

void Servers::openArtist(const QString& id) {
	if (shown_.isEmpty() || id.isEmpty()) return;
	int row = -1;
	for (int i = 0; i < artists_.count(); ++i)
		if (artists_.value(i, QStringLiteral("key")).toString() == id) row = i;
	place(QStringLiteral("artist"), id, row >= 0 ? artists_.value(row, QStringLiteral("name")).toString() : QString());
	albums_.reset({});
	if (jellyfin_shown()) {
		jellyfin_artist_albums(id, false);
		return;
	}
	ask(QStringLiteral("getArtist"), {{QStringLiteral("id"), id}}, [this](const QJsonObject& answer) {
		const QJsonObject artist = answer.value(QStringLiteral("artist")).toObject();
		heading_ = string_of(artist.value(QStringLiteral("name")));
		albums_.reset(album_rows(artist.value(QStringLiteral("album"))));
	});
}

void Servers::openAlbum(const QString& id) {
	if (shown_.isEmpty() || id.isEmpty()) return;
	place(QStringLiteral("album"), id, {});
	tracks_.reset({});
	album_songs(id, [this](const QJsonObject& album, const QVector<QVariantList>& songs) {
		heading_ = string_of(album.value(QStringLiteral("name")));
		const QString artist = string_of(album.value(QStringLiteral("artist")));
		const int year = (int)number_of(album.value(QStringLiteral("year")));
		heading_by_ = year > 0 && !artist.isEmpty() ? tr("%1, %2").arg(artist).arg(year) : year > 0 ? QString::number(year) : artist;
		heading_picture_ = picture(string_of(album.value(QStringLiteral("coverArt")), 200));
		tracks_.reset(songs);
	});
}

void Servers::album_songs(const QString& id, std::function<void(const QJsonObject& album, const QVector<QVariantList>& songs)> then, bool order) {
	if (!jellyfin_shown()) {
		ask(QStringLiteral("getAlbum"), {{QStringLiteral("id"), id}}, [this, then = std::move(then)](const QJsonObject& answer) {
			const QJsonObject album = answer.value(QStringLiteral("album")).toObject();
			then(album, track_rows(album.value(QStringLiteral("song"))));
		}, order);
		return;
	}
	// The album's songs, in the order of its discs and tracks; what the album is called, from them.
	int row = -1;
	for (int i = 0; i < albums_.count(); ++i)
		if (albums_.value(i, QStringLiteral("key")).toString() == id) row = i;
	QJsonObject known;
	if (row >= 0)
		known = QJsonObject{{QStringLiteral("name"), albums_.value(row, QStringLiteral("name")).toString()},
		                    {QStringLiteral("artist"), albums_.value(row, QStringLiteral("artist")).toString()},
		                    {QStringLiteral("year"), albums_.value(row, QStringLiteral("year")).toInt()}};
	ask_jellyfin(QStringLiteral("/Items"),
	             {{QStringLiteral("parentId"), id}, {QStringLiteral("includeItemTypes"), QStringLiteral("Audio")}, {QStringLiteral("recursive"), QStringLiteral("true")},
	              {QStringLiteral("sortBy"), QStringLiteral("ParentIndexNumber,IndexNumber,SortName")}},
	             [id, known, then = std::move(then)](const QJsonObject& answer) {
		             QVector<QVariantList> songs = jellyfin_tracks(answer.value(QStringLiteral("Items")));
		             std::stable_sort(songs.begin(), songs.end(), [](const QVariantList& a, const QVariantList& b) {
			             const int da = a[6].toInt(), db = b[6].toInt();
			             return da != db ? da < db : a[5].toInt() < b[5].toInt();
		             });
		             QJsonObject album = known;
		             const QJsonObject first = list_of(answer.value(QStringLiteral("Items"))).at(0).toObject();
		             if (album.value(QStringLiteral("name")).toString().isEmpty()) album.insert(QStringLiteral("name"), string_of(first.value(QStringLiteral("Album"))));
		             if (album.value(QStringLiteral("artist")).toString().isEmpty()) {
			             QString artist = string_of(first.value(QStringLiteral("AlbumArtist")));
			             if (artist.isEmpty()) artist = jellyfin_names(first.value(QStringLiteral("AlbumArtists")));
			             album.insert(QStringLiteral("artist"), artist);
		             }
		             if (album.value(QStringLiteral("year")).toInt() <= 0) album.insert(QStringLiteral("year"), (int)number_of(first.value(QStringLiteral("ProductionYear"))));
		             const QString with_tag = jellyfin_picture(first);
		             album.insert(QStringLiteral("coverArt"), with_tag.isEmpty() ? id : with_tag);
		             then(album, songs);
	             }, order);
}

void Servers::jellyfin_artist_albums(const QString& id, bool contributing) {
	// The albums the artist is the album artist of; where there are none, those they are on.
	ask_jellyfin(QStringLiteral("/Items"),
	             {{QStringLiteral("includeItemTypes"), QStringLiteral("MusicAlbum")}, {QStringLiteral("recursive"), QStringLiteral("true")},
	              {contributing ? QStringLiteral("artistIds") : QStringLiteral("albumArtistIds"), id},
	              {QStringLiteral("sortBy"), QStringLiteral("ProductionYear,SortName")}, {QStringLiteral("fields"), QStringLiteral("ChildCount")}},
	             [this, id, contributing](const QJsonObject& answer) {
		             const QVector<QVariantList> rows = jellyfin_albums(answer.value(QStringLiteral("Items")));
		             if (rows.isEmpty() && !contributing) {
			             jellyfin_artist_albums(id, true);
			             return;
		             }
		             if (heading_.isEmpty() && !rows.isEmpty()) heading_ = rows.front()[2].toString();
		             albums_.reset(rows);
	             });
}

void Servers::search(const QString& words) {
	const QString w = words.simplified();
	if (shown_.isEmpty() || w.isEmpty()) return;
	place(QStringLiteral("search"), {}, w);
	albums_.reset({});
	artists_.reset({});
	tracks_.reset({});
	if (jellyfin_shown()) {
		ask_jellyfin(QStringLiteral("/Artists"), {{QStringLiteral("searchTerm"), w}, {QStringLiteral("limit"), QStringLiteral("20")}, {QStringLiteral("fields"), QStringLiteral("ItemCounts")}}, [this, w](const QJsonObject& found) {
			artists_.reset(jellyfin_artists(found.value(QStringLiteral("Items"))));
			ask_jellyfin(QStringLiteral("/Items"),
			             {{QStringLiteral("searchTerm"), w}, {QStringLiteral("includeItemTypes"), QStringLiteral("MusicAlbum,Audio")}, {QStringLiteral("recursive"), QStringLiteral("true")},
			              {QStringLiteral("limit"), QStringLiteral("150")}, {QStringLiteral("fields"), QStringLiteral("ChildCount")}},
			             [this](const QJsonObject& answer) {
				             QJsonArray albums, songs;
				             for (const QJsonValue& v : list_of(answer.value(QStringLiteral("Items")))) {
					             const QString type = v.toObject().value(QStringLiteral("Type")).toString();
					             if (type == QStringLiteral("MusicAlbum")) albums.push_back(v);
					             else if (type == QStringLiteral("Audio")) songs.push_back(v);
				             }
				             albums_.reset(jellyfin_albums(albums));
				             tracks_.reset(jellyfin_tracks(songs));
				             if (artists_.count() + albums_.count() + tracks_.count() == 0) say(tr("Nothing on %1 has those words in its name.").arg(shownName()), false);
			             });
		});
		return;
	}
	ask(QStringLiteral("search3"),
	    {{QStringLiteral("query"), w}, {QStringLiteral("artistCount"), QStringLiteral("20")}, {QStringLiteral("albumCount"), QStringLiteral("40")}, {QStringLiteral("songCount"), QStringLiteral("100")}},
	    [this](const QJsonObject& answer) {
		    const QJsonObject found = answer.value(QStringLiteral("searchResult3")).toObject();
		    QVector<QVariantList> artists;
		    for (const QJsonValue& a : list_of(found.value(QStringLiteral("artist")))) {
			    const QJsonObject o = a.toObject();
			    const QString id = string_of(o.value(QStringLiteral("id")), 200);
			    if (!id.isEmpty()) artists.push_back({id, string_of(o.value(QStringLiteral("name"))), (int)number_of(o.value(QStringLiteral("albumCount"))), string_of(o.value(QStringLiteral("coverArt")), 200)});
		    }
		    artists_.reset(artists);
		    albums_.reset(album_rows(found.value(QStringLiteral("album"))));
		    tracks_.reset(track_rows(found.value(QStringLiteral("song"))));
		    if (artists_.count() + albums_.count() + tracks_.count() == 0) say(tr("Nothing on %1 has those words in its name.").arg(shownName()), false);
	    });
}

void Servers::goBack() {
	if (history_.isEmpty()) return;
	const Shown back = history_.takeLast();
	QVector<Shown> before = history_;
	if (back.view == QStringLiteral("albums")) showAlbums();
	else if (back.view == QStringLiteral("artists")) showArtists();
	else if (back.view == QStringLiteral("search")) search(back.heading);
	else if (back.view == QStringLiteral("artist")) openArtist(back.id);
	else if (back.view == QStringLiteral("album")) openAlbum(back.id);
	history_ = before;
	emit changed();
}

QVector<QVariantList> Servers::album_rows(const QJsonValue& list) const {
	QVector<QVariantList> rows;
	QSet<QString> seen;
	for (const QJsonValue& a : list_of(list)) {
		const QJsonObject o = a.toObject();
		const QString id = string_of(o.value(QStringLiteral("id")), 200);
		if (id.isEmpty() || seen.contains(id)) continue;
		seen.insert(id);
		QString name = string_of(o.value(QStringLiteral("name")));
		if (name.isEmpty()) name = string_of(o.value(QStringLiteral("title")));   // the older lists call it so
		rows.push_back({id, name, string_of(o.value(QStringLiteral("artist"))), (int)number_of(o.value(QStringLiteral("year"))),
		                (int)number_of(o.value(QStringLiteral("songCount"))), number_of(o.value(QStringLiteral("duration"))), string_of(o.value(QStringLiteral("coverArt")), 200)});
	}
	return rows;
}

QVector<QVariantList> Servers::track_rows(const QJsonValue& list) const {
	QVector<QVariantList> rows;
	for (const QJsonValue& v : list_of(list)) {
		const QJsonObject o = v.toObject();
		const QString id = string_of(o.value(QStringLiteral("id")), 200);
		if (id.isEmpty() || o.value(QStringLiteral("isDir")).toBool() || o.value(QStringLiteral("isVideo")).toBool()) continue;
		rows.push_back({id, string_of(o.value(QStringLiteral("title"))), string_of(o.value(QStringLiteral("artist"))), string_of(o.value(QStringLiteral("album"))),
		                string_of(o.value(QStringLiteral("albumId")), 200), (int)number_of(o.value(QStringLiteral("track"))), (int)number_of(o.value(QStringLiteral("discNumber"))),
		                number_of(o.value(QStringLiteral("duration"))), string_of(o.value(QStringLiteral("suffix")), 12).toUpper(), string_of(o.value(QStringLiteral("coverArt")), 200)});
	}
	return rows;
}

QVector<QVariantList> Servers::jellyfin_albums(const QJsonValue& items) {
	QVector<QVariantList> rows;
	QSet<QString> seen;
	for (const QJsonValue& v : list_of(items)) {
		const QJsonObject o = v.toObject();
		const QString id = string_of(o.value(QStringLiteral("Id")), 200);
		if (id.isEmpty() || seen.contains(id)) continue;
		seen.insert(id);
		QString artist = string_of(o.value(QStringLiteral("AlbumArtist")));
		if (artist.isEmpty()) artist = jellyfin_names(o.value(QStringLiteral("AlbumArtists")));
		if (artist.isEmpty()) artist = jellyfin_names(o.value(QStringLiteral("Artists")));
		rows.push_back({id, string_of(o.value(QStringLiteral("Name"))), artist, (int)number_of(o.value(QStringLiteral("ProductionYear"))),
		                (int)number_of(o.value(QStringLiteral("ChildCount"))), seconds_of_ticks(o.value(QStringLiteral("RunTimeTicks"))), jellyfin_picture(o)});
	}
	return rows;
}

QVector<QVariantList> Servers::jellyfin_tracks(const QJsonValue& items) {
	QVector<QVariantList> rows;
	for (const QJsonValue& v : list_of(items)) {
		const QJsonObject o = v.toObject();
		const QString id = string_of(o.value(QStringLiteral("Id")), 200);
		const QString type = o.value(QStringLiteral("Type")).toString();
		if (id.isEmpty() || (!type.isEmpty() && type != QStringLiteral("Audio"))) continue;
		QString artist = jellyfin_names(o.value(QStringLiteral("Artists")));
		if (artist.isEmpty()) artist = string_of(o.value(QStringLiteral("AlbumArtist")));
		const QString kind = string_of(o.value(QStringLiteral("Container")), 40).section(QLatin1Char(','), 0, 0).left(12).toUpper();
		rows.push_back({id, string_of(o.value(QStringLiteral("Name"))), artist, string_of(o.value(QStringLiteral("Album"))), string_of(o.value(QStringLiteral("AlbumId")), 200),
		                (int)number_of(o.value(QStringLiteral("IndexNumber"))), (int)number_of(o.value(QStringLiteral("ParentIndexNumber"))),
		                seconds_of_ticks(o.value(QStringLiteral("RunTimeTicks"))), kind, jellyfin_picture(o)});
	}
	return rows;
}

QVector<QVariantList> Servers::jellyfin_artists(const QJsonValue& items) {
	QVector<QVariantList> rows;
	for (const QJsonValue& v : list_of(items)) {
		const QJsonObject o = v.toObject();
		const QString id = string_of(o.value(QStringLiteral("Id")), 200);
		if (id.isEmpty()) continue;
		int albums = (int)number_of(o.value(QStringLiteral("AlbumCount")));
		if (albums == 0) albums = (int)number_of(o.value(QStringLiteral("ChildCount")));
		rows.push_back({id, string_of(o.value(QStringLiteral("Name"))), albums, jellyfin_picture(o)});
	}
	return rows;
}

std::vector<QueueItem> Servers::items_of(const QString& key, const RowModel& songs, int from, int to, QStringList& pictures) const {
	std::vector<QueueItem> items;
	for (int i = std::max(0, from); i < std::min(to, songs.count()); ++i) {
		QueueItem q;
		q.ref.path = arietta::server_path(key.toStdString(), songs.value(i, QStringLiteral("key")).toString().toStdString());
		q.title = songs.value(i, QStringLiteral("title")).toString().toStdString();
		q.artist = songs.value(i, QStringLiteral("artist")).toString().toStdString();
		q.album = songs.value(i, QStringLiteral("album")).toString().toStdString();
		q.seconds = songs.value(i, QStringLiteral("seconds")).toDouble();
		// Its album, for shuffling by albums, levelling by albums and crossfades.
		const QString album = songs.value(i, QStringLiteral("albumKey")).toString();
		if (!album.isEmpty()) q.group = q.loudness.album = "server " + key.toStdString() + "/" + album.toStdString();
		items.push_back(std::move(q));
		pictures.push_back(songs.value(i, QStringLiteral("picture")).toString());
	}
	return items;
}

void Servers::picturesFor(const QString& key, const std::vector<QueueItem>& items, const QStringList& pictures) {
	if (pictures_.isEmpty()) return;
	QHash<QString, QStringList> paths_of;      // picture -> the paths of the songs that have it
	for (size_t i = 0; i < items.size() && (qsizetype)i < pictures.size(); ++i)
		if (!pictures[(qsizetype)i].isEmpty()) paths_of[pictures[(qsizetype)i]].push_back(text(items[i].ref.path));
	for (auto it = paths_of.cbegin(); it != paths_of.cend(); ++it) {
		const QString file = picture_file(key, it.key(), 640);
		const QStringList paths = it.value();
		if (const QFileInfo there(file); there.exists() && !old_picture(there)) {
			for (const QString& p : paths) playback_->setPictureOf(p, file);
			continue;
		}
		const QString address = picture_address(key, it.key(), 640);
		if (QFileInfo::exists(file))           // shown meanwhile, and where the server does not answer
			for (const QString& p : paths) playback_->setPictureOf(p, file);
		if (address.isEmpty()) continue;
		QNetworkReply* reply = net_.get(request_of(address));
		const auto body = web_read(reply, 16 << 20);
		connect(reply, &QNetworkReply::finished, this, [this, reply, body, file, paths] {
			reply->deleteLater();
			const QByteArray& bytes = body->bytes;
			if (reply->error() != QNetworkReply::NoError || QImage::fromData(bytes).isNull()) return;
			QDir().mkpath(QFileInfo(file).path());
			QSaveFile out(file);
			if (!out.open(QIODevice::WriteOnly) || out.write(bytes) != bytes.size() || !out.commit()) return;
			for (const QString& p : paths) playback_->setPictureOf(p, file);
		});
	}
}

void Servers::play(const QString& key, const RowModel& songs, int row) {
	if (row < 0 || row >= songs.count()) return;
	QStringList pictures;
	std::vector<QueueItem> items = items_of(key, songs, 0, songs.count(), pictures);
	picturesFor(key, items, pictures);
	playback_->playItems(std::move(items), (size_t)row);
}

void Servers::queue(const QString& key, const RowModel& songs, int row, bool next) {
	const int from = row < 0 ? 0 : row, to = row < 0 ? songs.count() : row + 1;
	QStringList pictures;
	std::vector<QueueItem> items = items_of(key, songs, from, to, pictures);
	if (items.empty()) return;
	picturesFor(key, items, pictures);
	playback_->toQueue(std::move(items), next);
}

void Servers::playTracks(int row) { play(shown_, tracks_, row); }
void Servers::queueTracks(int row, bool next) { queue(shown_, tracks_, row, next); }

void Servers::playAlbum(const QString& id) {
	if (shown_.isEmpty() || id.isEmpty()) return;
	// Given up where the listener has chosen something else, or silence, before the server has said what is on it.
	album_songs(id, [this, key = shown_, asked = ++play_asked_, choices = playback_->choices()](const QJsonObject&, const QVector<QVariantList>& rows) {
		if (asked != play_asked_ || choices != playback_->choices()) return;
		RowModel songs{kTrackRoles};
		songs.reset(rows);
		play(key, songs, 0);
	}, true);
}

void Servers::queueAlbum(const QString& id, bool next) {
	if (shown_.isEmpty() || id.isEmpty()) return;
	album_songs(id, [this, next, key = shown_](const QJsonObject&, const QVector<QVariantList>& rows) {
		RowModel songs{kTrackRoles};
		songs.reset(rows);
		queue(key, songs, -1, next);
	}, true);
}

void Servers::listened(const arietta::Listened& what) {
	if (!what.counted) return;
	std::string key, item;
	if (!arietta::split_server_path(what.path, key, item)) return;
	QString address;
	const qint64 began = QDateTime::currentMSecsSinceEpoch() - (qint64)(what.seconds * 1000);
	{
		QMutexLocker lock(&mutex_);
		const Server* s = find(text(key));
		if (!s) return;
		if (s->kind == kJellyfin) {
			// Played, when it began: the server adds one to its count (servers before 10.9 have the older address).
			const QString when = QDateTime::fromMSecsSinceEpoch(began, QTimeZone::UTC).toString(Qt::ISODateWithMs);
			const QString item_path = QString::fromLatin1(QUrl::toPercentEncoding(text(item)));
			const QNetworkRequest now = jellyfin_request(*s, jellyfin_address(*s, QStringLiteral("/UserPlayedItems/") + item_path,
			                                                                     {{QStringLiteral("userId"), s->user_id}, {QStringLiteral("datePlayed"), when}}));
			const QNetworkRequest older = jellyfin_request(*s, jellyfin_address(*s, QStringLiteral("/Users/") + s->user_id + QStringLiteral("/PlayedItems/") + item_path,
			                                                                       {{QStringLiteral("datePlayed"), when}}));
			QNetworkReply* reply = net_.post(now, QByteArray());
			connect(reply, &QNetworkReply::finished, this, [this, reply, older] {
				if (reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() == 404) see_out(net_.post(older, QByteArray()));
			});
			see_out(reply);
			return;
		}
		address = address_of(*s, QStringLiteral("scrobble"),
		                     {{QStringLiteral("id"), text(item)}, {QStringLiteral("submission"), QStringLiteral("true")}, {QStringLiteral("time"), QString::number(began)}});
	}
	see_out(net_.get(request_of(address)));
}

// ---- the pictures

namespace {

class PictureResponse : public QQuickImageResponse, public QRunnable {
public:
	PictureResponse(QString address, QString file, QSize want, std::shared_ptr<const std::atomic<bool>> closing)
	    : address_(std::move(address)), file_(std::move(file)), want_(want), closing_(std::move(closing)) {
		setAutoDelete(false);
	}
	QQuickTextureFactory* textureFactory() const override { return QQuickTextureFactory::textureFactoryForImage(image_); }
	// No longer wanted (a tile scrolled away): not fetched, or no longer waited for.
	void cancel() override { cancelled_ = true; }
	void run() override {
		QImage image;
		const auto unwanted = [this] { return cancelled_.load() || closing_->load(); };
		if (!file_.isEmpty() && !unwanted()) image.load(file_);
		// One kept for long is asked for again: it may be another there by now. Without an answer it stays.
		if ((image.isNull() || old_picture(QFileInfo(file_))) && !address_.isEmpty() && !unwanted()) {
			// A thread of the pool with a loop of its own for the while. A picture is waited for eight
			// seconds at most, and not at all once it is no longer wanted or the window goes: a quit
			// waited for every picture asked for, each up to the thirty seconds of a server's answer.
			QNetworkAccessManager net;
			QEventLoop loop;
			QNetworkRequest asked = request_of(address_);
			asked.setTransferTimeout(8000);
			QNetworkReply* reply = net.get(asked);
			const auto body = web_read(reply, 16 << 20);
			QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
			QTimer look;
			QObject::connect(&look, &QTimer::timeout, reply, [reply, &unwanted] {
				if (unwanted()) reply->abort();
			});
			look.start(100);
			loop.exec();
			const QByteArray& bytes = body->bytes;
			QImage came;
			if (reply->error() == QNetworkReply::NoError && came.loadFromData(bytes)) image = came;
			if (!came.isNull() && !file_.isEmpty()) {
				QDir().mkpath(QFileInfo(file_).path());
				QSaveFile out(file_);
				if (out.open(QIODevice::WriteOnly) && out.write(bytes) == bytes.size()) out.commit();
			}
			delete reply;
		}
		if (!image.isNull() && want_.isValid() && !want_.isEmpty()) image = image.scaled(want_, Qt::KeepAspectRatio, Qt::SmoothTransformation);
		image_ = image;
		emit finished();
	}

private:
	QString address_, file_;
	QSize want_;
	QImage image_;
	std::shared_ptr<const std::atomic<bool>> closing_;
	std::atomic<bool> cancelled_{false};
};

}  // namespace

ServerPictures::ServerPictures(Servers* servers) : servers_(servers), closing_(std::make_shared<std::atomic<bool>>(false)) { pool_.setMaxThreadCount(4); }

ServerPictures::~ServerPictures() {
	// What waits ends at once and what is fetched is let go of; the pool's own end then waits
	// only for that.
	closing_->store(true);
	pool_.waitForDone();
}

QQuickImageResponse* ServerPictures::requestImageResponse(const QString& id, const QSize& requested) {
	// "<key>/<the picture's id>", at the next of three sizes up from what is asked for.
	const qsizetype slash = id.indexOf(QLatin1Char('/'));
	const QString key = slash > 0 ? id.left(slash) : QString();
	const QString picture = slash > 0 ? QUrl::fromPercentEncoding(id.mid(slash + 1).toUtf8()) : QString();
	const int want = std::max(requested.width(), requested.height());
	const int size = want <= 0 || want > 320 ? 640 : want > 160 ? 320 : 160;
	auto* response = new PictureResponse(servers_->picture_address(key, picture, size), servers_->picture_file(key, picture, size), requested, closing_);
	pool_.start(response);
	return response;
}
