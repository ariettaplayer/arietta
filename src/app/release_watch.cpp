// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "release_watch.h"

#ifdef _WIN32
#include <windows.h>
#endif

#include <QDateTime>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkRequest>
#include <QRegularExpression>

#include <algorithm>
#include <memory>

#if defined(__linux__)
#include "engine/realtime.h"
#endif
#include "playback.h"
#include "web_agent.h"

namespace {

constexpr qint64 kLargest = 1 << 20;           // what is read of an answer at most
constexpr int kWait = 20000;                   // ms for an answer
constexpr qint64 kDay = 24 * 3600;             // s between questions that were answered
constexpr qint64 kHourMs = 3600 * 1000;        // ms after a question that got no answer

// The project's page on GitHub ("https://github.com/ariettaplayer/arietta"), or none.
QString project_page() {
	const QString address = QString::fromLatin1(ARIETTA_ADDRESS);
	static const QRegularExpression github(QStringLiteral("^https://github\\.com/[A-Za-z0-9_.-]+/[A-Za-z0-9_.-]+$"));
	return github.match(address).hasMatch() ? address : QString();
}

}  // namespace

std::vector<int> release_numbers(const QString& version) {
	static const QRegularExpression form(QStringLiteral("^v?(\\d{1,4})\\.(\\d{1,4})(?:\\.(\\d{1,4}))?(?:\\.(\\d{1,4}))?$"));
	const QRegularExpressionMatch m = form.match(version);
	if (!m.hasMatch()) return {};
	std::vector<int> numbers;
	for (int i = 1; i <= 4; ++i)
		if (m.capturedLength(i) > 0) numbers.push_back(m.captured(i).toInt());
	return numbers;
}

bool later_release(const QString& version, const QString& than) {
	std::vector<int> a = release_numbers(version), b = release_numbers(than);
	if (a.empty() || b.empty()) return false;
	a.resize(4, 0);
	b.resize(4, 0);
	return a > b;
}

ReleaseWatch::ReleaseWatch(Playback* playback, int start_delay_ms, QObject* parent) : QObject(parent), playback_(playback) {
	if (const QString page = project_page(); !page.isEmpty())
		address_ = QStringLiteral("https://api.github.com/repos/") + page.mid(QStringLiteral("https://github.com/").size());
	first_look_.setSingleShot(true);
	first_look_.setInterval(std::max(0, start_delay_ms));
	connect(&first_look_, &QTimer::timeout, this, &ReleaseWatch::lookIfDue);
	every_hour_.setInterval((int)kHourMs);
	connect(&every_hour_, &QTimer::timeout, this, &ReleaseWatch::lookIfDue);
	if (on()) {
		first_look_.start();
		every_hour_.start();
	}
}

ReleaseWatch::~ReleaseWatch() {
	if (reply_) reply_->abort();
}

bool from_store() {
	static const bool packaged = [] {
#ifdef _WIN32
		// (Looked up: Wine and Windows before 8 need not have it.)
		using Name = LONG(WINAPI*)(UINT32*, PWSTR);
		if (const HMODULE kernel = GetModuleHandleW(L"kernel32.dll"))
			if (const auto name = reinterpret_cast<Name>(reinterpret_cast<void*>(GetProcAddress(kernel, "GetCurrentPackageFullName")))) {
				UINT32 length = 0;
				return name(&length, nullptr) == ERROR_INSUFFICIENT_BUFFER;
			}
#endif
		return false;
	}();
	return packaged || qEnvironmentVariableIsSet("ARIETTA_TEST_STORE");      // (tests only)
}

bool ReleaseWatch::on() const { return !from_store() && playback_->setting(QStringLiteral("releases"), false).toBool(); }

bool ReleaseWatch::askFirst() const {
	return may_ask_ && !from_store() && !on() && !playback_->setting(QStringLiteral("releasesAsked"), false).toBool();
}

void ReleaseWatch::answerFirst(bool on) {
	playback_->setSetting(QStringLiteral("releasesAsked"), true);
	setOn(on);
	emit changed();
}

void ReleaseWatch::setOn(bool on) {
	if (on == this->on()) return;
	playback_->setSetting(QStringLiteral("releases"), on);
	if (on) {
		every_hour_.start();
		first_look_.stop();
		// The listener's own doing: asked now unless a day has not passed since an answer (a
		// question that got none an hour ago does not hold it back, as it holds back the timer).
		if (due()) lookNow();
	} else {
		every_hour_.stop();
		first_look_.stop();
		if (!busy()) say({}, false);
	}
	emit changed();
}

QString ReleaseWatch::own() const { return QStringLiteral(ARIETTA_VERSION); }

QString ReleaseWatch::newer() const {
	const QString newest = playback_->setting(QStringLiteral("releasesNewest")).toString();
	return later_release(newest, own()) ? newest : QString();
}

QString ReleaseWatch::page() const {
	const QString version = newer(), project = project_page();
	if (version.isEmpty() || project.isEmpty()) return {};
	return project + QStringLiteral("/releases/tag/v") + version;
}

bool ReleaseWatch::flatpak() const {
#if defined(__linux__)
	return arietta::in_flatpak();
#else
	return false;
#endif
}

void ReleaseWatch::say(const QString& words, bool failed) {
	said_ = words;
	failed_ = failed;
	emit changed();
}

bool ReleaseWatch::due() const {
	const qint64 looked = playback_->setting(QStringLiteral("releasesLooked"), 0).toLongLong();
	const qint64 now = QDateTime::currentSecsSinceEpoch();
	return !(looked > 0 && now >= looked && now - looked < kDay);
}

void ReleaseWatch::lookIfDue() {
	if (!on() || busy()) return;
	if (since_try_.isValid() && since_try_.elapsed() < kHourMs) return;
	if (due()) lookNow();
}

void ReleaseWatch::lookNow() {
	if (busy() || from_store()) return;
	if (address_.isEmpty()) {
		say(tr("This Arietta does not know where its releases are published."), true);
		return;
	}
	QNetworkRequest request(QUrl(address_ + QStringLiteral("/releases/latest")));
	request.setHeader(QNetworkRequest::UserAgentHeader, web_agent());
	request.setRawHeader("Accept", "application/vnd.github+json");
	request.setTransferTimeout(kWait);
	request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
	QNetworkReply* reply = net_.get(request);
	reply_ = reply;
	since_try_.start();
	say(tr("Asking GitHub…"), false);
	// Read as it comes, and let go of once it is longer than an answer about a release can be.
	reply->setReadBufferSize(256 << 10);
	auto body = std::make_shared<QByteArray>();
	const auto read = [reply, body] {
		if (reply->property("cut").toBool()) return;
		const qint64 told = reply->header(QNetworkRequest::ContentLengthHeader).toLongLong();
		if (told <= kLargest) body->append(reply->readAll());
		if (told > kLargest || body->size() > kLargest) {
			reply->setProperty("cut", true);
			body->clear();
			reply->abort();
		}
	};
	connect(reply, &QNetworkReply::readyRead, this, read);
	connect(reply, &QNetworkReply::finished, this, [this, reply, body, read] {
		reply->deleteLater();
		reply_ = nullptr;
		read();
		const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
		if (reply->property("cut").toBool()) {
			say(tr("GitHub's answer was too long to be about a release."), true);
			return;
		}
		if (status == 403 || status == 429) {
			say(tr("GitHub asked Arietta to wait; it looks again later."), true);
			return;
		}
		if (reply->error() != QNetworkReply::NoError && status == 0) {
			say(tr("GitHub could not be reached: %1").arg(reply->errorString()), true);
			return;
		}
		const QJsonDocument doc = QJsonDocument::fromJson(*body);
		const QString tag = doc.isObject() ? doc.object().value(QStringLiteral("tag_name")).toString() : QString();
		if (status != 200 || release_numbers(tag).empty()) {
			say(tr("GitHub gave an answer Arietta does not understand (%1).").arg(status), true);
			return;
		}
		since_try_.invalidate();
		playback_->setSetting(QStringLiteral("releasesLooked"), QDateTime::currentSecsSinceEpoch());
		take(tag.startsWith(QLatin1Char('v')) ? tag.mid(1) : tag);
	});
}

void ReleaseWatch::take(const QString& version) {
	playback_->setSetting(QStringLiteral("releasesNewest"), version);
	if (!later_release(version, own())) {
		say(tr("This is the newest release, %1.").arg(own()), false);
		return;
	}
	say({}, false);
	// Said once in the bar; under the setting for as long as it is newer.
	if (playback_->setting(QStringLiteral("releasesSaid")).toString() != version) {
		playback_->setSetting(QStringLiteral("releasesSaid"), version);
		playback_->noteForListener(tr("Arietta %1 is out: Settings, General, has its page.").arg(version));
	}
}
