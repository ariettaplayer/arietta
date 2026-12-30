// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// What Arietta calls itself to the services it asks (the catalogue, the station directory,
// ListenBrainz): its name and version and, once the project has a public address, that address,
// which MusicBrainz asks of every program as a way to reach whoever makes it
// (`-DARIETTA_ADDRESS=...`, set in CMakeLists.txt). Nothing about the listener or the computer.
#include <QByteArray>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QUrl>

#include <memory>

#ifndef ARIETTA_ADDRESS
#define ARIETTA_ADDRESS ""
#endif

inline QByteArray web_agent() {
	const QByteArray address = QByteArrayLiteral(ARIETTA_ADDRESS);
	return QByteArrayLiteral("Arietta/" ARIETTA_VERSION) + (address.isEmpty() ? QByteArrayLiteral(" (music player)") : " ( " + address + " )");
}

// A question to any of them. Without a language of its own every request says the computer's ("hr-HR,en,*"):
// nobody needs to know it, and no answer read here is another in another language.
inline QNetworkRequest web_request(const QUrl& url) {
	QNetworkRequest request(url);
	request.setHeader(QNetworkRequest::UserAgentHeader, web_agent());
	request.setRawHeader("Accept-Language", "en");
	request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
	return request;
}

// An answer that broke off: it began (the status is there) and its end never came. Half a picture shows,
// and half a list reads as a whole one.
inline bool web_broke_off(const QNetworkReply* reply) {
	return reply->error() != QNetworkReply::NoError && reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() / 100 == 2;
}

// More than any service has to say of what it was told or asked (whole lists are another matter).
constexpr qint64 kLongestWord = 1 << 20;

// What a reply brings, read as it comes and let go of once it is longer than `most` (or at once, where it
// says that it will be). Qt reads on a thread of its own, faster than the window hears of it, so its buffer is
// small: it stops reading while that is full. Whole when the reply's `finished` is handled by whoever
// connects to that after this.
struct WebBody {
	QByteArray bytes;
	bool too_long = false;
};
inline std::shared_ptr<WebBody> web_read(QNetworkReply* reply, qint64 most) {
	auto body = std::make_shared<WebBody>();
	reply->setReadBufferSize(256 << 10);
	const auto take = [reply, body, most] {
		if (body->too_long) return;
		const qint64 told = reply->header(QNetworkRequest::ContentLengthHeader).toLongLong();
		if (told <= most) body->bytes += reply->readAll();
		if (told > most || body->bytes.size() > most) {
			body->too_long = true;
			body->bytes.clear();
			reply->abort();
		}
	};
	QObject::connect(reply, &QNetworkReply::readyRead, reply, take);
	QObject::connect(reply, &QNetworkReply::finished, reply, take);
	return body;
}
