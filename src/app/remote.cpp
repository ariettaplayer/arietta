// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/remote.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <future>

#include <QBuffer>
#include <QCryptographicHash>
#include <QFile>
#include <QImage>
#include <QPainter>
#include <QSvgRenderer>
#include <QHostInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRandomGenerator>
#include <QUrl>
#include <QUrlQuery>

#include "app/cover_provider.h"
#include "app/library_store.h"
#include "app/playback.h"
#include "engine/net.h"
#include "engine/qr_code.h"

using namespace arietta;

namespace {

QByteArray hash_of(const QByteArray& key) { return QCryptographicHash::hash(key, QCryptographicHash::Sha256).toHex(); }

// An address of the listener's own network (or of this computer).
bool is_local(const std::string& address) {
	unsigned a = 0, b = 0, c = 0, d = 0;
	if (std::sscanf(address.c_str(), "%u.%u.%u.%u", &a, &b, &c, &d) != 4) return false;
	return a == 10 || a == 127 || (a == 172 && b >= 16 && b <= 31) || (a == 192 && b == 168) || (a == 169 && b == 254);
}

// Whether a request names this computer as a phone's browser does when it was given one of the
// addresses shown under Settings: by number, as "localhost", or by the computer's name on the
// network ("name" or "name.local"). A page from anywhere else can have a browser on the network
// send requests here under a name of the page's own that the page's server points at this
// computer for the moment ("DNS rebinding"); the browser then counts what comes back as the
// page's, and the page could try figures at the door. Requests without a name (not from a
// browser) are taken.
bool names_this_computer(const std::map<std::string, std::string>& headers) {
	const auto host = headers.find("host");
	if (host == headers.end()) return true;
	QString name = QString::fromStdString(host->second).trimmed().toLower();
	if (name.startsWith(QLatin1Char('['))) return true;            // an address of IPv6 by number
	const int colon = name.lastIndexOf(QLatin1Char(':'));
	if (colon >= 0) name.truncate(colon);
	if (name.endsWith(QLatin1Char('.'))) name.chop(1);
	unsigned a = 0, b = 0, c = 0, d = 0;
	char rest = 0;
	if (std::sscanf(name.toLatin1().constData(), "%u.%u.%u.%u%c", &a, &b, &c, &d, &rest) == 4 && a < 256 && b < 256 && c < 256 && d < 256) return true;
	if (name == QLatin1String("localhost") || name.endsWith(QLatin1String(".local"))) return true;
	const QString mine = QHostInfo::localHostName().toLower();
	const QString domain = QHostInfo::localDomainName().toLower();
	return !mine.isEmpty() && (name == mine || (!domain.isEmpty() && name == mine + QLatin1Char('.') + domain));
}

// Whether what a browser says of the page that asks is this one's own: a page from anywhere can post
// here, though it cannot read the answer, and wrong figures shut the door for everybody.
bool from_this_page(const std::map<std::string, std::string>& headers) {
	const auto origin = headers.find("origin"), host = headers.find("host");
	if (origin == headers.end()) return true;                      // no browser, or nothing it need say it of
	return host != headers.end() && QString::fromStdString(origin->second).compare(QStringLiteral("http://") + QString::fromStdString(host->second), Qt::CaseInsensitive) == 0;
}

QByteArray json(const QJsonObject& o) { return QJsonDocument(o).toJson(QJsonDocument::Compact); }

void send(net::Stream& to, int status, const QByteArray& type, const QByteArray& body, const char* keep = "no-store") {
	const std::string head = http_head(status, {{"Content-Type", type.toStdString()},
	                                            {"Content-Length", std::to_string(body.size())},
	                                            {"Connection", "close"},
	                                            {"Cache-Control", keep},
	                                            {"X-Content-Type-Options", "nosniff"},
	                                            {"Referrer-Policy", "no-referrer"},
	                                            // The page's own files and nothing else: nothing from anywhere on the internet, no script written into a page.
	                                            {"Content-Security-Policy", "default-src 'self'; img-src 'self' data:; style-src 'self'; script-src 'self'; frame-ancestors 'none'"}});
	if (to.write_all(head.data(), head.size(), 5000)) to.write_all(body.constData(), (size_t)body.size(), 15000);
}

// The files the page is made of, by the names the page asks for them under.
struct Built {
	const char* asked;
	const char* file;
	const char* type;
};
const Built kBuilt[] = {{"/", ":/arietta/remote/remote.html", "text/html; charset=utf-8"},
                        {"/remote.css", ":/arietta/remote/remote.css", "text/css; charset=utf-8"},
                        {"/remote.js", ":/arietta/remote/remote.js", "text/javascript; charset=utf-8"},
                        {"/mark.svg", ":/arietta/branding/logo/arietta-mark-on-dark.svg", "image/svg+xml"},
                        {"/manifest.webmanifest", ":/arietta/remote/manifest.webmanifest", "application/manifest+json"},
                        {"/font/regular.ttf", ":/arietta/branding/font/AriettaSans-Regular.ttf", "font/ttf"},
                        {"/font/light.ttf", ":/arietta/branding/font/AriettaSans-Light.ttf", "font/ttf"},
                        {"/font/bold.ttf", ":/arietta/branding/font/AriettaSans-Bold.ttf", "font/ttf"}};

}  // namespace

Remote::Remote(Playback* playback, LibraryStore* library, QString covers, uint16_t port, bool only_here, bool allowed, QObject* parent)
	: QObject(parent), playback_(playback), library_(library), covers_(std::move(covers)), port_(port), only_here_(only_here), allowed_(allowed) {
	for (const QVariant& key : playback_->setting(QStringLiteral("remotePhones")).toList()) keys_.push_back(key.toByteArray());
	connect(playback_, &Playback::queueChanged, this, [this] { ++queue_changes_; });
	connect(playback_, &Playback::lyricsChanged, this, [this] { ++lyrics_changes_; });
	newCode();
	if (playback_->setting(QStringLiteral("remote"), false).toBool()) setOn(true);
}

Remote::~Remote() {
	closing_ = true;
	close_door();
}

void Remote::open_door() {
	if (door_ || !allowed_) return;
	std::string why;
	door_ = LanDoor::open(port_, only_here_, &why);
	if (!door_) {
		problem_ = tr("The phone cannot reach Arietta: %1").arg(QString::fromStdString(why));
		return;
	}
	problem_.clear();
	closing_ = false;
	at_the_door_ = door_->answer("/", [this](net::Stream& connection, const HttpRequest& request) { take(connection, request); });
}

void Remote::close_door() {
	// (Answers that wait for the window's thread give up when they see `closing_`; this waits for them.)
	closing_ = true;
	at_the_door_.reset();
	door_.reset();
}

void Remote::setOn(bool on) {
	if (on == on_ && (!on || door_ || !allowed_)) return;
	on_ = on;
	if (on) open_door();
	else close_door();
	playback_->setSetting(QStringLiteral("remote"), on);
	emit changed();
}

QStringList Remote::addresses() const {
	QStringList out;
	if (!door_) return out;
	if (only_here_) return {QStringLiteral("http://127.0.0.1:%1").arg(door_->port())};
	for (const std::string& mine : in_order(net::own_addresses(), net::outward_address()))
		if (is_local(mine)) out.push_back(QStringLiteral("http://%1:%2").arg(QString::fromStdString(mine)).arg(door_->port()));
	return out;
}

std::vector<std::string> Remote::in_order(std::vector<std::string> addresses, const std::string& outward) {
	std::stable_partition(addresses.begin(), addresses.end(), [&](const std::string& a) { return a == outward; });
	return addresses;
}

QString Remote::code() const { return code_.left(3) + QLatin1Char(' ') + code_.mid(3); }

QString Remote::pairAddress() const {
	const QStringList at = addresses();
	return at.isEmpty() ? QString() : at.front() + QStringLiteral("/#pair=") + code_;
}

QStringList Remote::qr() const {
	const QString address = pairAddress();
	QStringList rows;
	if (address.isEmpty()) return rows;
	const auto code = qr_code(address.toStdString(), QrLevel::Medium);
	if (!code) return rows;
	for (int y = 0; y < code->size; ++y) {
		QString row(code->size, QLatin1Char('0'));
		for (int x = 0; x < code->size; ++x)
			if (code->dark(x, y)) row[x] = QLatin1Char('1');
		rows.push_back(row);
	}
	return rows;
}

QByteArray Remote::icon(int size) {
	static std::mutex mutex;
	static QMap<int, QByteArray> made;
	std::lock_guard lock(mutex);
	if (made.contains(size)) return made.value(size);
	// The whole square on the night (a phone cuts its own shape out of it), the mark a little
	// inside, so that a round cut-out leaves it whole.
	QImage picture(size, size, QImage::Format_ARGB32_Premultiplied);
	picture.fill(QColor(0x13, 0x13, 0x16));
	QSvgRenderer drawing(QStringLiteral(":/arietta/branding/icons/hicolor/scalable/apps/arietta.svg"));
	if (!drawing.isValid()) return {};
	{
		QPainter painter(&picture);
		painter.setRenderHint(QPainter::Antialiasing);
		const double inset = size * 0.06;
		drawing.render(&painter, QRectF(inset, inset, size - 2 * inset, size - 2 * inset));
	}
	QByteArray png;
	QBuffer buffer(&png);
	buffer.open(QIODevice::WriteOnly);
	picture.convertToFormat(QImage::Format_RGB32).save(&buffer, "PNG");
	made.insert(size, png);
	return png;
}

int Remote::phones() const {
	std::lock_guard lock(mutex_);
	return (int)keys_.size();
}

void Remote::newCode() {
	code_ = QStringLiteral("%1").arg(QRandomGenerator::system()->bounded(1000000), 6, 10, QLatin1Char('0'));
	wrong_ = 0;
	shut_ = 0;
	shut_until_ = {};
	emit changed();
}

void Remote::keep() {
	QVariantList kept;
	{
		std::lock_guard lock(mutex_);
		for (const QByteArray& key : keys_) kept.push_back(QString::fromLatin1(key));
	}
	playback_->setSetting(QStringLiteral("remotePhones"), kept);
}

void Remote::forgetPhones() {
	{
		std::lock_guard lock(mutex_);
		keys_.clear();
	}
	keep();
	newCode();
}

bool Remote::has_key(const QByteArray& key) const {
	if (key.size() < 32) return false;
	const QByteArray hash = hash_of(key);
	std::lock_guard lock(mutex_);
	return keys_.contains(hash);
}

Remote::Reply Remote::in_the_window(std::function<Reply()> work) {
	auto promise = std::make_shared<std::promise<Reply>>();
	std::future<Reply> answer = promise->get_future();
	// What the work throws is the phone's "500", not the end of the program (it runs inside Qt's
	// event loop, which lets no exception through).
	QMetaObject::invokeMethod(
		this,
		[promise, work = std::move(work)] {
			try {
				promise->set_value(work());
			} catch (...) {
				promise->set_value({500, json({{"error", "it went wrong here"}})});
			}
		},
		Qt::QueuedConnection);
	while (answer.wait_for(std::chrono::milliseconds(50)) != std::future_status::ready)
		if (closing_) return {503, json({{"error", "Arietta is closing"}})};
	return answer.get();
}

// One asking, on a thread of the door's.
void Remote::take(net::Stream& connection, const HttpRequest& request) {
	if (!is_local(connection.peer_address())) return send(connection, 403, "text/plain; charset=utf-8", "Arietta answers on its own network only.\n");
	if (!names_this_computer(request.headers))
		return send(connection, 403, "text/plain; charset=utf-8", "Arietta answers at the addresses it shows under Settings only.\n");
	if (request.method != "GET" && request.method != "HEAD" && !from_this_page(request.headers))
		return send(connection, 403, "text/plain; charset=utf-8", "Arietta takes this from its own page only.\n");
	const QUrl asked = QUrl::fromEncoded(QByteArray::fromStdString(request.target));
	const QString path = asked.path();
	const QUrlQuery query(asked);
	QMap<QString, QString> with;
	for (const auto& [name, value] : query.queryItems(QUrl::FullyDecoded)) with[name] = value;

	// The page's own files: for anybody on the network (they hold nothing of the listener's).
	if (request.method == "GET")
		for (const Built& built : kBuilt)
			if (path == QLatin1String(built.asked)) {
				QFile file(QString::fromLatin1(built.file));
				if (!file.open(QIODevice::ReadOnly)) return send(connection, 404, "text/plain", "");
				return send(connection, 200, built.type, file.readAll(), std::strncmp(built.asked, "/font/", 6) == 0 ? "max-age=86400" : "no-cache");
			}
	// The icon for a phone's home screen: also for anybody.
	if (request.method == "GET" && (path == QLatin1String("/icon-180.png") || path == QLatin1String("/icon-192.png") || path == QLatin1String("/icon-512.png"))) {
		const QByteArray png = icon(path.mid(6, 3).toInt());
		if (png.isEmpty()) return send(connection, 404, "text/plain", "");
		return send(connection, 200, "image/png", png, "max-age=86400");
	}
	const QJsonObject body = QJsonDocument::fromJson(QByteArray::fromStdString(request.body)).object();
	const auto reply = [&](const Reply& r) { send(connection, r.status, r.type, r.body); };

	// Letting a phone in.
	if (path == QLatin1String("/api/pair") && request.method == "POST") {
		const QString from = QString::fromStdString(connection.peer_address());
		return reply(in_the_window([this, body, from] { return pair(body, from); }));
	}
	// Everything else is for phones that have a key: in a header, or (for a picture, which a page asks for by address) behind it.
	const auto header = request.headers.find("x-arietta-key");
	const QByteArray key = header != request.headers.end() ? QByteArray::fromStdString(header->second) : with.value(QStringLiteral("k")).toLatin1();
	if (!has_key(key)) return reply({401, json({{"error", "this phone has not been let in"}})});

	if (path.startsWith(QLatin1String("/cover/")) && request.method == "GET") {
		// The small copy of the album's picture, made now if it is not there (this thread is none of the window's).
		const qint64 album = path.mid(7).toLongLong();
		const QString file = album > 0 ? CoverProvider::copy_file(library_->file(), covers_, album, 320) : QString();
		QFile picture(file);
		if (file.isEmpty() || !picture.open(QIODevice::ReadOnly)) return send(connection, 404, "text/plain", "");
		const QByteArray bytes = picture.readAll();
		return send(connection, 200, bytes.startsWith("\x89PNG") ? "image/png" : "image/jpeg", bytes, "private, max-age=3600");
	}
	if (path == QLatin1String("/api/state") && request.method == "GET") return reply(in_the_window([this] { return state(); }));
	if (path == QLatin1String("/api/queue") && request.method == "GET") return reply(in_the_window([this] { return queue(); }));
	if (path == QLatin1String("/api/do") && request.method == "POST") return reply(in_the_window([this, body] { return act(body); }));
	if (path.startsWith(QLatin1String("/api/")) && request.method == "GET") {
		const QString what = path.mid(5);
		return reply(in_the_window([this, what, with] { return lists(what, with); }));
	}
	reply({404, json({{"error", "there is no such thing here"}})});
}

Remote::Reply Remote::pair(const QJsonObject& asked, const QString& from) {
	const QDateTime now = QDateTime::currentDateTimeUtc();
	// Five wrong tries shut the door for a minute (`shut_seconds_`); the second time, until the listener asks for
	// other figures at the computer. So these figures can be guessed at ten times, one chance in
	// a hundred thousand. (Five a minute for as long as one liked would have been seven thousand
	// a day: in a month, one chance in five for a program left running on the network.)
	constexpr int kShutForGood = 2;
	if (shut_ >= kShutForGood)
		return {429, json({{"error", "Too many wrong tries. Ask for new figures under Settings in Arietta."}, {"wait", -1}})};
	if (shut_until_.isValid() && now < shut_until_)
		return {429, json({{"error", "Too many wrong tries. Wait a minute, or ask for new figures under Settings in Arietta."}, {"wait", (int)now.secsTo(shut_until_) + 1}})};
	QString typed = asked.value("code").toString();
	typed.remove(QLatin1Char(' '));
	if (typed != code_) {
		if (++wrong_ >= 5) {
			shut_until_ = now.addSecs(shut_seconds_);
			wrong_ = 0;
			++shut_;
		}
		return {403, json({{"error", "Those are not the figures Arietta shows under Settings."}})};
	}
	// Let in: a key of its own, and other figures for the next phone.
	QByteArray key(32, 0);
	for (char& c : key) c = (char)QRandomGenerator::system()->bounded(256);
	key = key.toHex();
	{
		std::lock_guard lock(mutex_);
		keys_.push_back(hash_of(key));
		while (keys_.size() > 32) keys_.pop_front();
	}
	keep();
	newCode();
	playback_->tellListener(tr("A phone at %1 was let in to control Arietta.").arg(from));
	return {200, json({{"key", QString::fromLatin1(key)}})};
}

Remote::Reply Remote::state() const {
	QJsonObject output{{"kind", playback_->outputKind()}, {"id", playback_->outputId()}, {"name", QStringLiteral("The system's default output")}};
	if (playback_->outputKind() != QLatin1String("default") && !playback_->outputName().isEmpty()) output["name"] = playback_->outputName();       // (nobody has listed them yet)
	RowModel* outputs = playback_->outputs();
	for (int i = 0; i < outputs->count(); ++i)
		if (outputs->value(i, "chosen").toBool()) output["name"] = outputs->value(i, "name").toString();
	if (playback_->outputKind() == QLatin1String("none")) output["name"] = QStringLiteral("No sound");
	// The rating of what plays, where it is a track of the library (-1 where it can have none).
	const qint64 track = playback_->trackId();
	const int rating = track > 0 ? library_->ratingOf(track) : -1;
	return {200, json({{"playing", playback_->playing()},
	                   {"rating", rating},
	                   {"track", track},
	                   {"lyrics", playback_->lyrics().isEmpty() ? 0 : lyrics_changes_ + 1},
	                   {"paused", playback_->paused()},
	                   {"title", playback_->title()},
	                   {"artist", playback_->artist()},
	                   {"album", playback_->albumTitle()},
	                   {"albumId", playback_->albumId()},
	                   {"position", playback_->position()},
	                   {"duration", playback_->duration()},
	                   {"live", playback_->live()},
	                   {"rate", playback_->pace()},
	                   {"volumeDb", playback_->volumeDb()},
	                   {"repeat", playback_->repeat()},
	                   {"shuffle", playback_->shuffleMode()},
	                   {"path", playback_->pathText()},
	                   {"source", playback_->sourceText()},
	                   {"exact", playback_->bitPerfect()},
	                   {"message", playback_->message()},
	                   {"queue", playback_->queue()->count()},
	                   {"index", playback_->currentIndex()},
	                   {"queueChanges", queue_changes_},
	                   {"output", output}})};
}

Remote::Reply Remote::queue() const {
	// What is around the entry being heard: a queue may be a whole library.
	RowModel* rows = playback_->queue();
	const int index = playback_->currentIndex();
	const int from = std::max(0, index - 20), to = std::min(rows->count(), from + 300);
	QJsonArray entries;
	for (int i = from; i < to; ++i)
		entries.push_back(QJsonObject{{"id", rows->value(i, "entryId").toLongLong()}, {"title", rows->value(i, "title").toString()}, {"artist", rows->value(i, "artist").toString()},
		                              {"seconds", rows->value(i, "seconds").toDouble()}, {"current", i == index}});
	return {200, json({{"from", from}, {"total", rows->count()}, {"entries", entries}})};
}

Remote::Reply Remote::act(const QJsonObject& a) {
	const QString what = a.value("do").toString();
	const qint64 id = a.value("id").toInteger();
	if (what == QLatin1String("toggle")) playback_->togglePause();
	else if (what == QLatin1String("next")) playback_->next();
	else if (what == QLatin1String("previous")) playback_->previous();
	else if (what == QLatin1String("stop")) playback_->stop();
	else if (what == QLatin1String("seek")) playback_->seek(std::max(0.0, a.value("to").toDouble()));
	else if (what == QLatin1String("volume")) playback_->setVolumeDb(std::clamp(a.value("db").toDouble(), -100.0, 0.0));
	else if (what == QLatin1String("repeat")) playback_->cycleRepeat();
	else if (what == QLatin1String("shuffle")) playback_->cycleShuffle();
	else if (what == QLatin1String("entry")) playback_->playEntry(id);
	else if (what == QLatin1String("album")) playback_->playAlbum(id, std::max(0, a.value("index").toInt()));
	else if (what == QLatin1String("queue-album")) playback_->queueAlbum(id, a.value("next").toBool());
	else if (what == QLatin1String("queue-track")) playback_->queueTrack(id, a.value("next").toBool());
	else if (what == QLatin1String("all")) playback_->playAlbums(QStringLiteral("all"), std::clamp(a.value("how").toInt(), 0, 2));
	else if (what == QLatin1String("station")) {
		// Only a station kept in the library, by its number (a phone does not name addresses).
		RowModel* stations = library_->stations();
		int row = -1;
		for (int i = 0; i < stations->count() && row < 0; ++i)
			if (stations->value(i, "stationId").toLongLong() == id) row = i;
		if (row < 0) return {400, json({{"error", "that station is not among those kept"}})};
		playback_->playStation(stations->value(row, "url").toString(), stations->value(row, "name").toString());
	}
	else if (what == QLatin1String("output")) {
		// Only one of the outputs listed (a phone does not name devices or addresses of its own).
		const QString kind = a.value("kind").toString(), output = a.value("id").toString();
		RowModel* outputs = playback_->outputs();
		bool listed = false;
		for (int i = 0; i < outputs->count() && !listed; ++i) listed = outputs->value(i, "kind").toString() == kind && outputs->value(i, "outputId").toString() == output;
		if (!listed) return {400, json({{"error", "that output is not among those Arietta lists"}})};
		playback_->chooseOutput(kind, output);
	}
	else if (what == QLatin1String("outputs")) playback_->listOutputs();
	else if (what == QLatin1String("rate")) {
		if (playback_->trackId() <= 0) return {400, json({{"error", "only a track of the library can be rated"}})};
		// The track its marks stood beside: what plays may be the next one by now.
		const qint64 seen = (qint64)a.value("track").toDouble();
		const int marks = std::clamp(a.value("marks").toInt(), 0, 5);
		if (seen <= 0 || seen == playback_->trackId()) playback_->rateWhatPlays(marks);
		else if (library_->holds(seen)) library_->rate(seen, marks * 2);
		else return {400, json({{"error", "that track is not in the library"}})};
	}
	else if (what == QLatin1String("playlist") || what == QLatin1String("queue-playlist")) {
		if (!library_->hasPlaylist(id)) return {400, json({{"error", "there is no such playlist"}})};
		if (what == QLatin1String("playlist")) playback_->playPlaylist(id, std::max(0, a.value("index").toInt()), (qint64)a.value("entry").toDouble());
		else playback_->queuePlaylist(id, a.value("next").toBool());
	}
	else if (what == QLatin1String("dismiss")) playback_->dismissMessage();
	else return {400, json({{"error", "Arietta does not know what that asks of it"}})};
	return {200, json({{"ok", true}})};
}

Remote::Reply Remote::lists(const QString& what, const QMap<QString, QString>& with) {
	const qint64 id = with.value(QStringLiteral("id")).toLongLong();
	if (what == QLatin1String("albums")) return {200, json(library_->remoteAlbums(with.value(QStringLiteral("from")).toInt(), std::clamp(with.value(QStringLiteral("count"), QStringLiteral("60")).toInt(), 1, 200)))};
	if (what == QLatin1String("album")) return {200, json(library_->remoteAlbum(id))};
	if (what == QLatin1String("artists")) return {200, json(library_->remoteArtists())};
	if (what == QLatin1String("artist")) return {200, json(library_->remoteArtist(id))};
	if (what == QLatin1String("search")) return {200, json(library_->remoteSearch(with.value(QStringLiteral("q"))))};
	if (what == QLatin1String("playlists")) return {200, json(library_->remotePlaylists())};
	if (what == QLatin1String("playlist")) return {200, json(library_->remotePlaylist(id))};
	if (what == QLatin1String("lyrics")) {
		// The words of what plays, with their times (the listener's shift in them) where they have any.
		QJsonArray lines;
		for (const QVariant& line : playback_->lyrics()) {
			const QVariantMap m = line.toMap();
			lines.push_back(QJsonObject{{"at", m.value(QStringLiteral("at")).toDouble()}, {"text", m.value(QStringLiteral("text")).toString()}});
		}
		return {200, json({{"timed", playback_->lyricsTimed()}, {"from", playback_->lyricsFrom()}, {"lines", lines}, {"version", lines.isEmpty() ? 0 : lyrics_changes_ + 1}})};
	}
	if (what == QLatin1String("stations")) {
		// Their names, not their addresses: the phone plays them by number.
		QJsonArray list;
		RowModel* stations = library_->stations();
		for (int i = 0; i < stations->count(); ++i)
			list.push_back(QJsonObject{{"id", stations->value(i, "stationId").toLongLong()}, {"name", stations->value(i, "name").toString()}, {"genre", stations->value(i, "genre").toString()}});
		return {200, json({{"stations", list}})};
	}
	if (what == QLatin1String("outputs")) {
		QJsonArray list;
		RowModel* outputs = playback_->outputs();
		// Nobody has looked yet (the window lists them when its settings are opened): looked for now.
		if (outputs->count() == 0 && !playback_->listingOutputs()) playback_->listOutputs();
		for (int i = 0; i < outputs->count(); ++i)
			list.push_back(QJsonObject{{"kind", outputs->value(i, "kind").toString()}, {"id", outputs->value(i, "outputId").toString()}, {"name", outputs->value(i, "name").toString()},
			                           {"detail", outputs->value(i, "detail").toString()}, {"chosen", outputs->value(i, "chosen").toBool()}});
		return {200, json({{"listing", playback_->listingOutputs()}, {"outputs", list}})};
	}
	return {404, json({{"error", "there is no such thing here"}})};
}
