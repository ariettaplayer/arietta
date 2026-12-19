// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "headphone_lookup.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QSaveFile>
#include <QUrl>
#include <QVariantMap>

#include <algorithm>
#include <memory>
#include <string>

#include "engine/eq.h"
#include "library/text.h"
#include "playback.h"
#include "web_agent.h"

namespace {

constexpr qint64 kLargestList = 8 << 20;       // the list is some 850 kB
constexpr qint64 kLargestProfile = 64 << 10;   // a profile is under a kilobyte
constexpr int kWait = 30000;                   // ms for an answer
constexpr qint64 kDay = 24 * 3600;             // s a list is used before it is asked for again
constexpr int kMostShown = 40;

const char* const kListName = "autoeq-index.md";

QString default_base() {
	return QStringLiteral("https://raw.githubusercontent.com/jaakkopasanen/AutoEq/master/results");
}

// A name of a folder in the list's places.
bool plain_folder(const QString& name) {
	if (name.isEmpty() || name == QLatin1String(".") || name == QLatin1String("..") || name.size() > 200) return false;
	for (const QChar c : name)
		if (c.unicode() < 0x20 || c.unicode() == 0x7f || c == QLatin1Char('\\') || c == QLatin1Char('/')) return false;
	return true;
}

// Folded for finding: as `fold`, and the same without spaces ("hd 650" and "hd650").
std::string folded(const QString& s) { return arietta::fold(s.toStdString()); }
std::string compact(std::string s) {
	std::erase(s, ' ');
	return s;
}

// The measurers AutoEq's own page names, in its order; the others after them.
int measurer_rank(const QString& measurer) {
	static const QStringList first = {QStringLiteral("oratory1990"), QStringLiteral("crinacle"), QStringLiteral("Innerfidelity"), QStringLiteral("Rtings")};
	const qsizetype at = first.indexOf(measurer);
	return at < 0 ? (int)first.size() : (int)at;
}

}  // namespace

std::vector<HeadphoneProfile> parse_headphone_index(const QByteArray& index) {
	static const QRegularExpression line_form(QStringLiteral("^- \\[(.+)\\]\\(\\./(\\S+)\\) by (.+?)(?: on (.+))?$"));
	std::vector<HeadphoneProfile> profiles;
	for (const QByteArray& raw : index.split('\n')) {
		const QString line = QString::fromUtf8(raw).trimmed();
		if (!line.startsWith(QLatin1String("- ["))) continue;
		const QRegularExpressionMatch m = line_form.match(line);
		if (!m.hasMatch()) continue;
		// The place as a path of names (it is written with %20 for a space, and "(" as it is).
		const QString place = QUrl::fromPercentEncoding(m.captured(2).toUtf8());
		const QStringList parts = place.split(QLatin1Char('/'));
		if (parts.size() != 3 || !std::all_of(parts.begin(), parts.end(), plain_folder)) continue;
		HeadphoneProfile p;
		p.name = m.captured(1);
		p.measurer = m.captured(3);
		p.rig = parts[1];
		p.place = place;
		// The link's words are the headphone's folder, and who measured it is the first folder.
		if (p.name != parts[2] || p.measurer != parts[0]) continue;
		profiles.push_back(std::move(p));
	}
	return profiles;
}

std::vector<int> find_headphones(const std::vector<HeadphoneProfile>& profiles, const QString& words, int most, int* found) {
	const std::string asked = folded(words);
	std::vector<std::string> wanted;
	for (const std::string& w : arietta::fold_words(words.toStdString()))
		if (!w.empty()) wanted.push_back(w);
	if (found) *found = 0;
	if (wanted.empty()) return {};
	const std::string asked_compact = compact(asked);
	struct Hit {
		int rank, measurer, index;
		std::string key;
	};
	std::vector<Hit> hits;
	for (size_t i = 0; i < profiles.size(); ++i) {
		const std::string name = folded(profiles[i].name), name_compact = compact(name);
		bool all = true, at_starts = true;
		for (const std::string& w : wanted) {
			const size_t at = name.find(w);
			if (at == std::string::npos && name_compact.find(w) == std::string::npos) {
				all = false;
				break;
			}
			if (at == std::string::npos || (at > 0 && name[at - 1] != ' ')) at_starts = false;
		}
		if (!all) continue;
		// The model typed without its maker ("hd 650") counts as a name that begins so.
		const int rank = name == asked || name_compact == asked_compact                                ? 0
		                 : name_compact.starts_with(asked_compact) || name_compact.ends_with(asked_compact) ? 1
		                 : at_starts                                                                     ? 2
		                                                                                                 : 3;
		hits.push_back({rank, measurer_rank(profiles[i].measurer), (int)i, arietta::sort_key(profiles[i].name.toStdString())});
	}
	std::sort(hits.begin(), hits.end(), [&](const Hit& a, const Hit& b) {
		if (a.rank != b.rank) return a.rank < b.rank;
		if (a.key != b.key) return a.key < b.key;
		if (a.measurer != b.measurer) return a.measurer < b.measurer;
		return profiles[a.index].measurer.compare(profiles[b.index].measurer, Qt::CaseInsensitive) < 0;
	});
	if (found) *found = (int)hits.size();
	std::vector<int> shown;
	for (size_t i = 0; i < hits.size() && (int)i < most; ++i) shown.push_back(hits[i].index);
	return shown;
}

QString headphone_profile_address(const QString& base, const HeadphoneProfile& profile) {
	QString address = base;
	for (const QString& part : profile.place.split(QLatin1Char('/'))) address += QLatin1Char('/') + QString::fromLatin1(QUrl::toPercentEncoding(part));
	return address + QLatin1Char('/') + QString::fromLatin1(QUrl::toPercentEncoding(profile.name + QStringLiteral(" ParametricEQ.txt")));
}

HeadphoneLookup::HeadphoneLookup(Playback* playback, const QString& cache, QObject* parent)
    : QObject(parent), playback_(playback), cache_(cache), base_(default_base()) {}

HeadphoneLookup::~HeadphoneLookup() {
	if (reply_) reply_->abort();
}

void HeadphoneLookup::say(const QString& words, bool failed) {
	said_ = words;
	failed_ = failed;
	emit changed();
}

void HeadphoneLookup::ask(const QString& address, qint64 largest,
                          std::function<void(int, const QByteArray&, bool, const QString&)> done) {
	QNetworkRequest request{QUrl(address)};
	request.setHeader(QNetworkRequest::UserAgentHeader, web_agent());
	request.setTransferTimeout(kWait);
	request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
	QNetworkReply* reply = net_.get(request);
	reply_ = reply;
	// Read as it comes, and let go of once it is longer than such a file can be.
	reply->setReadBufferSize(256 << 10);
	auto body = std::make_shared<QByteArray>();
	const auto read = [reply, body, largest] {
		if (reply->property("cut").toBool()) return;
		const qint64 told = reply->header(QNetworkRequest::ContentLengthHeader).toLongLong();
		if (told <= largest) body->append(reply->readAll());
		if (told > largest || body->size() > largest) {
			reply->setProperty("cut", true);
			body->clear();
			reply->abort();
		}
	};
	connect(reply, &QNetworkReply::readyRead, this, read);
	connect(reply, &QNetworkReply::finished, this, [this, reply, body, read, done] {
		reply->deleteLater();
		reply_ = nullptr;
		read();
		const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
		const bool cut = reply->property("cut").toBool();
		done(status, *body, cut, reply->error() != QNetworkReply::NoError && status == 0 && !cut ? reply->errorString() : QString());
	});
}

bool HeadphoneLookup::load_kept() {
	const qint64 now = QDateTime::currentSecsSinceEpoch();
	if (!profiles_.empty() && now >= loaded_at_ && now - loaded_at_ < kDay) return true;
	if (cache_.isEmpty()) return false;
	const QString file = cache_ + QLatin1Char('/') + QLatin1String(kListName);
	const QFileInfo info(file);
	if (!info.exists() || info.size() > kLargestList) return false;
	const qint64 at = info.lastModified().toSecsSinceEpoch();
	if (now < at || now - at >= kDay) return false;
	QFile f(file);
	if (!f.open(QIODevice::ReadOnly)) return false;
	std::vector<HeadphoneProfile> kept = parse_headphone_index(f.readAll());
	if (kept.empty()) return false;
	profiles_ = std::move(kept);
	loaded_at_ = at;
	return true;
}

void HeadphoneLookup::search(const QString& words) {
	words_ = words.trimmed();
	if (words_.isEmpty()) {
		results_.clear();
		more_ = 0;
		say({}, false);
		return;
	}
	if (load_kept()) {
		show(words_);
		return;
	}
	if (busy()) return;                   // the list is on its way; the newest words are looked for then
	say(tr("Asking the AutoEq project for its list of headphones…"), false);
	ask(base_ + QStringLiteral("/INDEX.md"), kLargestList, [this](int status, const QByteArray& body, bool cut, const QString& error) {
		if (cut) return say(tr("The AutoEq project's answer was too long to be its list of headphones."), true);
		if (!error.isEmpty()) return say(tr("The AutoEq project could not be reached: %1").arg(error), true);
		std::vector<HeadphoneProfile> list = status == 200 ? parse_headphone_index(body) : std::vector<HeadphoneProfile>{};
		if (list.empty()) return say(tr("The AutoEq project gave an answer Arietta does not understand (%1).").arg(status), true);
		profiles_ = std::move(list);
		loaded_at_ = QDateTime::currentSecsSinceEpoch();
		if (!cache_.isEmpty() && QDir().mkpath(cache_)) {
			QSaveFile f(cache_ + QLatin1Char('/') + QLatin1String(kListName));
			if (f.open(QIODevice::WriteOnly)) {
				f.write(body);
				f.commit();
			}
		}
		show(words_);
	});
}

void HeadphoneLookup::show(const QString& words) {
	int found = 0;
	results_.clear();
	for (const int i : find_headphones(profiles_, words, kMostShown, &found)) {
		const HeadphoneProfile& p = profiles_[i];
		results_.push_back(QVariantMap{{QStringLiteral("name"), p.name}, {QStringLiteral("measurer"), p.measurer},
		                               {QStringLiteral("rig"), p.rig}, {QStringLiteral("index"), i}});
	}
	more_ = found - (int)results_.size();
	if (found == 0) say(tr("No headphones of that name in the AutoEq project's list of %n.", "", (int)profiles_.size()), false);
	else say({}, false);
}

void HeadphoneLookup::take(int index) {
	if (busy() || index < 0 || index >= (int)profiles_.size()) return;
	const HeadphoneProfile p = profiles_[index];
	say(tr("Fetching the profile of %1 measured by %2…").arg(p.name, p.measurer), false);
	ask(headphone_profile_address(base_, p), kLargestProfile, [this, p](int status, const QByteArray& body, bool cut, const QString& error) {
		if (cut) return say(tr("The AutoEq project's answer was too long to be a profile."), true);
		if (!error.isEmpty()) return say(tr("The AutoEq project could not be reached: %1").arg(error), true);
		const QString name = p.name + QStringLiteral(" (") + p.measurer + QLatin1Char(')');
		const arietta::EqProfile profile = arietta::parse_eq(std::string_view(body.constData(), (size_t)body.size()), name.toStdString());
		if (status != 200 || profile.bands.empty()) return say(tr("The AutoEq project has no profile Arietta can read for %1 (%2).").arg(p.name).arg(status), true);
		const QString kept = playback_->keepEqText(name, body, profile.passed_over);
		if (kept.isEmpty()) return say({}, true);         // Playback said why in the bar
		say(tr("\"%1\" is kept among your profiles and is in use.").arg(kept), false);
	});
}
