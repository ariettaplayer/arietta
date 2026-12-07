// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/station_finder.h"
#include "app/web_agent.h"

#include <QDnsLookup>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRandomGenerator>
#include <QSet>
#include <QUrl>
#include <QUrlQuery>
#include <algorithm>

#include "app/library_store.h"
#include "app/playback.h"
#include "engine/radio.h"
#include "library/library.h"

namespace {

constexpr qint64 kLargest = 4 << 20;                         // what is read of an answer at most
constexpr int kWait = 15000;                                  // for a server to answer

QByteArray agent() { return web_agent(); }

QString text_of(const QJsonValue& v) {
	if (v.isString()) return v.toString().simplified();
	if (v.isDouble()) return QString::number(v.toDouble());
	return {};
}

bool network_address(const QString& url) {
	const QUrl u(url);
	return u.isValid() && (u.scheme() == QLatin1String("http") || u.scheme() == QLatin1String("https")) && !u.host().isEmpty();
}

}  // namespace

StationFinder::StationFinder(LibraryStore* library, Playback* playback, QObject* parent) : QObject(parent), library_(library), playback_(playback) {
	// What the library keeps comes and goes: the rows say which of those found are kept.
	connect(library_->stations(), &RowModel::countChanged, this, &StationFinder::markKept);
}

void StationFinder::setAddress(const QString& api) { fixed_ = api; }

QString StationFinder::server() const {
	if (!fixed_.isEmpty()) return fixed_;
	if (servers_.isEmpty()) return QStringLiteral("https://all.api.radio-browser.info");
	return QStringLiteral("https://") + servers_[server_at_ % servers_.size()];
}

void StationFinder::say(const QString& words, bool failed) {
	said_ = words;
	failed_ = failed;
	emit changed();
}

void StationFinder::search(const QString& words, bool by_genre) {
	words_ = words.simplified();
	by_genre_ = by_genre;
	++generation_;
	if (reply_) {
		QNetworkReply* old = std::exchange(reply_, nullptr);
		old->abort();
		old->deleteLater();
	}
	if (words_.isEmpty()) {
		found_.reset({});
		say({}, false);
		return;
	}
	server_at_ = 0;
	if (fixed_.isEmpty() && servers_.isEmpty()) return servers_then_ask();
	ask();
}

void StationFinder::servers_then_ask() {
	looking_up_ = true;
	say(StationFinder::tr("Looking for the directory’s servers…"), false);
	auto* dns = new QDnsLookup(QDnsLookup::SRV, QStringLiteral("_api._tcp.radio-browser.info"), this);
	const int generation = generation_;
	connect(dns, &QDnsLookup::finished, this, [this, dns, generation] {
		dns->deleteLater();
		looking_up_ = false;
		QStringList names;
		if (dns->error() == QDnsLookup::NoError)
			for (const QDnsServiceRecord& r : dns->serviceRecords()) {
				const QString name = r.target().endsWith(QLatin1Char('.')) ? r.target().chopped(1) : r.target();
				// Only the directory's own servers: an answer about anything else is not followed.
				if (name.endsWith(QLatin1String(".api.radio-browser.info")) && !names.contains(name)) names.push_back(name);
			}
		// In an order of chance, as the directory asks, so that no one server gets everybody.
		std::shuffle(names.begin(), names.end(), *QRandomGenerator::global());
		servers_ = names;
		if (generation == generation_) ask();
	});
	dns->lookup();
}

void StationFinder::ask() {
	QUrl url(server() + QStringLiteral("/json/stations/search"));
	QUrlQuery q;
	q.addQueryItem(by_genre_ ? QStringLiteral("tag") : QStringLiteral("name"), words_);
	q.addQueryItem(QStringLiteral("limit"), QString::number(kMost));
	q.addQueryItem(QStringLiteral("hidebroken"), QStringLiteral("true"));
	q.addQueryItem(QStringLiteral("order"), QStringLiteral("clickcount"));
	q.addQueryItem(QStringLiteral("reverse"), QStringLiteral("true"));
	url.setQuery(q);
	QNetworkRequest request(url);
	request.setHeader(QNetworkRequest::UserAgentHeader, agent());
	request.setTransferTimeout(kWait);
	request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
	reply_ = net_.get(request);
	say(StationFinder::tr("Looking…"), false);
	QNetworkReply* reply = reply_;
	connect(reply, &QNetworkReply::downloadProgress, this, [reply](qint64 got, qint64) {
		if (got > kLargest) reply->abort();
	});
	connect(reply, &QNetworkReply::finished, this, [this, reply] { tookAnswer(reply); });
}

void StationFinder::tookAnswer(QNetworkReply* reply) {
	reply->deleteLater();
	if (reply != reply_) return;                             // given up for a newer search
	reply_ = nullptr;
	const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
	if (reply->error() != QNetworkReply::NoError || status != 200) {
		// The next server, if there is one not yet asked.
		if (fixed_.isEmpty() && server_at_ + 1 < servers_.size()) {
			++server_at_;
			return ask();
		}
		found_.reset({});
		const QString why = reply->error() == QNetworkReply::OperationCanceledError && reply->bytesAvailable() + 1 > kLargest
		                        ? StationFinder::tr("its answer was far too long")
		                    : status != 0 ? StationFinder::tr("it answered %1").arg(status)
		                                  : reply->errorString();
		return say(StationFinder::tr("The directory of stations could not be reached (%1). Is this computer on the internet?").arg(why), true);
	}
	found_.reset(stations_from(reply->readAll()));
	markKept();
	const int n = found_.count();
	const QString said = n == 0 ? (by_genre_ ? tr("No station of the directory has “%1” in its genres.") : tr("No station of the directory has “%1” in its name.")).arg(words_)
	                     : n >= kMost ? (by_genre_ ? tr("The %1 most listened to of the stations with “%2” in their genres.") : tr("The %1 most listened to of the stations with “%2” in their name.")).arg(n).arg(words_)
	                     : (by_genre_ ? tr("%n station(s) with “%1” in their genres.", "", n) : tr("%n station(s) with “%1” in their name.", "", n)).arg(words_);
	say(said, false);
}

QVector<QVariantList> StationFinder::stations_from(const QByteArray& json) {
	QVector<QVariantList> rows;
	const QJsonDocument doc = QJsonDocument::fromJson(json);
	if (!doc.isArray()) return rows;
	QSet<QString> seen;
	for (const QJsonValue& v : doc.array()) {
		if (!v.isObject() || rows.size() >= kMost) continue;
		const QJsonObject o = v.toObject();
		const QString key = text_of(o.value("stationuuid"));
		const QString name = text_of(o.value("name")).left(200);
		// The address with its playlist and forwarding resolved, else the one that was given.
		QString url = text_of(o.value("url_resolved"));
		if (!network_address(url)) url = text_of(o.value("url"));
		if (key.isEmpty() || name.isEmpty() || !network_address(url) || seen.contains(key)) continue;
		seen.insert(key);
		const QString homepage = text_of(o.value("homepage"));
		QStringList genres = text_of(o.value("tags")).split(QLatin1Char(','), Qt::SkipEmptyParts);
		for (QString& g : genres) g = g.trimmed();
		genres.removeAll(QString());
		if (genres.size() > 4) genres = genres.mid(0, 4);
		QString country = text_of(o.value("countrycode")).toUpper();
		if (country.size() != 2) country.clear();
		// Kilobits a second; a few entries say bits.
		int kbps = o.value("bitrate").toInt();
		if (kbps > 10000) kbps /= 1000;
		rows.push_back({key, name, url, network_address(homepage) ? homepage : QString(), genres.join(QStringLiteral(", ")), country,
		                text_of(o.value("codec")).left(20), std::max(kbps, 0), false});
	}
	return rows;
}

void StationFinder::markKept() {
	if (found_.count() == 0) return;
	QSet<QString> kept;
	RowModel* stations = library_->stations();
	for (int i = 0; i < stations->count(); ++i) kept.insert(stations->value(i, "url").toString());
	for (int i = 0; i < found_.count(); ++i) {
		const bool now = kept.contains(found_.value(i, "url").toString());
		if (now != found_.value(i, "kept").toBool()) found_.set(i, "kept", now);
	}
}

void StationFinder::clicked(const QString& key) {
	// The directory's count of what is played (it asks every program for this). Nothing waits
	// for the answer, and nothing is said if there is none.
	QNetworkRequest request(QUrl(server() + QStringLiteral("/json/url/") + QString::fromLatin1(QUrl::toPercentEncoding(key))));
	request.setHeader(QNetworkRequest::UserAgentHeader, agent());
	request.setTransferTimeout(kWait);
	QNetworkReply* reply = net_.get(request);
	connect(reply, &QNetworkReply::finished, reply, &QObject::deleteLater);
}

void StationFinder::play(int row) {
	if (row < 0 || row >= found_.count()) return;
	playback_->playStation(found_.value(row, "url").toString(), found_.value(row, "name").toString());
	clicked(found_.value(row, "key").toString());
}

void StationFinder::queue(int row, bool next) {
	if (row < 0 || row >= found_.count()) return;
	playback_->queueStation(found_.value(row, "url").toString(), found_.value(row, "name").toString(), next);
}

void StationFinder::keep(int row) {
	if (row < 0 || row >= found_.count()) return;
	arietta::StationRow s;
	s.name = found_.value(row, "name").toString().toStdString();
	s.url = found_.value(row, "url").toString().toStdString();
	s.homepage = found_.value(row, "homepage").toString().toStdString();
	s.genre = found_.value(row, "genre").toString().toStdString();
	s.country = found_.value(row, "country").toString().toStdString();
	s.source = "radio-browser:" + found_.value(row, "key").toString().toStdString();
	library_->keepStation(s);
	markKept();
}
