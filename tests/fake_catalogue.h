// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// A web service of the test's own making (a catalogue, ListenBrainz, a music server), for the
// tests of the app and of its window.
#include <QBuffer>
#include <QColor>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QHostAddress>
#include <QImage>
#include <QList>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTimer>
#include <QtNetwork/qtnetworkglobal.h>
#if QT_CONFIG(ssl)
#include <QSslCertificate>
#include <QSslKey>
#include <QSslSocket>
#endif
#include <algorithm>
#include <functional>
#include <utility>

namespace {

// A catalogue of the test's own making: it answers on this computer what the test tells it
// to, and notes what it was asked. Nothing here goes anywhere.
class FakeCatalogue : public QTcpServer {
public:
	struct Asked {
		QString path, agent;
		qint64 at = 0;
		QByteArray method, auth, body;     // the request's method, its Authorization, what it sent
	};
	QList<Asked> asked;
	// What to answer to a path: the status and what is sent. Not given: 404.
	std::function<std::pair<int, QByteArray>(const QString& path)> answer;
	// The same, from the whole request (used where it is given).
	std::function<std::pair<int, QByteArray>(const Asked&)> answer_asked;
	QByteArray headers;                // more lines of head for every answer ("Name: value\r\n")
	int busy_first = 0;                // so many questions are answered with "busy" before any is answered
	int tls_hellos = 0;                // TLS handshakes begun with it while it speaks plain HTTP (answered 400, as servers do)
	QList<qint64> sent;                // of each answer, the bytes handed on when its connection closed
	QElapsedTimer clock;

#if QT_CONFIG(ssl)
	// Speaks HTTPS from now on, with this certificate and key (PEM), as `host`.
	void speak_tls(const QByteArray& certificate, const QByteArray& key, const QString& host) {
		certificate_ = QSslCertificate(certificate);
		key_ = QSslKey(key, QSsl::Ec);
		host_ = host;
	}
#endif

	FakeCatalogue() {
		clock.start();
		listen(QHostAddress::LocalHost, 0);
		connect(this, &QTcpServer::newConnection, this, [this] {
			while (QTcpSocket* socket = nextPendingConnection()) {
				connect(socket, &QTcpSocket::readyRead, this, [this, socket] {
					if (!socket->property("got").isValid()) socket->setProperty("got", QByteArray());
					const QByteArray got = socket->property("got").toByteArray() + socket->readAll();
					socket->setProperty("got", got);
					if (got.startsWith('\x16') && !socket->property("answered").toBool()) {
						// A TLS hello at a port that speaks plain HTTP.
						++tls_hellos;
						socket->setProperty("answered", true);
						socket->write("HTTP/1.1 400 X\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
						socket->disconnectFromHost();
						return;
					}
					const qsizetype head_end = got.indexOf("\r\n\r\n");
					if (head_end < 0 || socket->property("answered").toBool()) return;
					const QList<QByteArray> lines = got.left(head_end).split('\n');
					Asked a;
					qsizetype length = 0;
					for (const QByteArray& line : lines) {
						const QByteArray lower = line.toLower();
						if (lower.startsWith("user-agent:")) a.agent = QString::fromLatin1(line.mid(11)).trimmed();
						if (lower.startsWith("authorization:")) a.auth = line.mid(14).trimmed();
						if (lower.startsWith("content-length:")) length = line.mid(15).trimmed().toLongLong();
					}
					if (got.size() < head_end + 4 + length) return;   // the rest of what it sends is still coming
					socket->setProperty("answered", true);
					a.method = lines[0].split(' ').value(0);
					a.path = QString::fromLatin1(lines[0].split(' ').value(1));
					a.body = got.mid(head_end + 4, length);
					a.at = clock.elapsed();
					asked.push_back(a);
					std::pair<int, QByteArray> out{404, "not here"};
					if (busy_first > 0) {
						--busy_first;
						out = {503, "{\"error\": \"busy\"}"};
					} else if (answer_asked) {
						out = answer_asked(a);
					} else if (answer) {
						out = answer(a.path);
					}
					socket->write("HTTP/1.1 " + QByteArray::number(out.first) + " X\r\nContent-Length: " + QByteArray::number(out.second.size()) +
					              "\r\nConnection: close\r\n" + (out.first == 503 ? "Retry-After: 0\r\n" : "") + headers + "\r\n" + out.second);
					socket->disconnectFromHost();
				});
				connect(socket, &QTcpSocket::bytesWritten, socket, [socket](qint64 n) { socket->setProperty("sent", socket->property("sent").toLongLong() + n); });
				connect(socket, &QTcpSocket::disconnected, socket, [this, socket] {
					if (socket->property("answered").toBool()) sent << socket->property("sent").toLongLong();
					socket->deleteLater();
				});
			}
		});
	}
	QString address() const {
		return host_.isEmpty() ? QStringLiteral("http://127.0.0.1:%1").arg(serverPort()) : QStringLiteral("https://%1:%2").arg(host_).arg(serverPort());
	}
	// What it counts as sent of its answer to `path` to a client that asks and then reads nothing for
	// a second. Where that is nearly all of a large answer, the system takes what a program hands
	// it whatever the other side reads (Wine does), and what was sent says nothing of what was read.
	qint64 sent_to_one_who_reads_nothing(const QString& path) {
		const qsizetype before = sent.size();
		QTcpSocket reader;
		reader.connectToHost(QStringLiteral("127.0.0.1"), serverPort());
		if (!reader.waitForConnected(5000)) return -1;
		reader.write("GET " + path.toUtf8() + " HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n");
		reader.setReadBufferSize(1);
		QEventLoop loop;
		QTimer::singleShot(1000, &loop, &QEventLoop::quit);
		loop.exec();
		reader.abort();
		for (int i = 0; i < 200 && sent.size() == before; ++i) {
			QTimer::singleShot(10, &loop, &QEventLoop::quit);
			loop.exec();
		}
		return sent.size() > before ? sent.last() : -1;
	}
	int asked_for(const QString& beginning) const {
		return (int)std::count_if(asked.begin(), asked.end(), [&](const Asked& a) { return a.path.startsWith(beginning); });
	}

protected:
	void incomingConnection(qintptr handle) override {
#if QT_CONFIG(ssl)
		if (!host_.isEmpty()) {
			auto* socket = new QSslSocket(this);
			if (!socket->setSocketDescriptor(handle)) {
				delete socket;
				return;
			}
			socket->setLocalCertificate(certificate_);
			socket->setPrivateKey(key_);
			connect(socket, &QAbstractSocket::errorOccurred, socket, [socket] { socket->abort(); });
			socket->startServerEncryption();
			addPendingConnection(socket);
			return;
		}
#endif
		QTcpServer::incomingConnection(handle);
	}

private:
	QString host_;   // where it speaks HTTPS: the name its certificate is for
#if QT_CONFIG(ssl)
	QSslCertificate certificate_;
	QSslKey key_;
#endif
};

QByteArray a_picture(int size) {
	QImage image(size, size, QImage::Format_RGB32);
	image.fill(QColor(200, 30, 20));
	QByteArray bytes;
	QBuffer buffer(&bytes);
	buffer.open(QIODevice::WriteOnly);
	image.save(&buffer, "PNG");
	return bytes;
}

}  // namespace
