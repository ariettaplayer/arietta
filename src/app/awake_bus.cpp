// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/awake_bus.h"

#include <QDBusMessage>
#include <QDBusObjectPath>
#include <QDBusPendingCall>
#include <QDBusPendingCallWatcher>
#include <QFileInfo>

namespace {
constexpr uint kSleep = 4;           // the same number for GNOME's session manager and the portal
struct Place {
	const char *service, *path, *interface;
};
constexpr Place kPlaces[] = {
    {"org.freedesktop.PowerManagement", "/org/freedesktop/PowerManagement/Inhibit", "org.freedesktop.PowerManagement.Inhibit"},
    {"org.gnome.SessionManager", "/org/gnome/SessionManager", "org.gnome.SessionManager"},
    {"org.freedesktop.portal.Desktop", "/org/freedesktop/portal/desktop", "org.freedesktop.portal.Inhibit"},
};
QDBusMessage call(int way, const char* method) {
	const Place& p = kPlaces[way];
	QDBusMessage m = QDBusMessage::createMethodCall(QLatin1String(p.service), QLatin1String(p.path), QLatin1String(p.interface), QLatin1String(method));
	m.setAutoStartService(false);
	return m;
}
}  // namespace

bool AwakeOnTheBus::in_a_flatpak() { return QFileInfo::exists(QStringLiteral("/.flatpak-info")); }

AwakeOnTheBus::AwakeOnTheBus(const QDBusConnection& bus, bool portal_first) : bus_(bus) {
	ways_ = portal_first ? QList<Way>{Portal, PowerManagement, SessionManager} : QList<Way>{PowerManagement, SessionManager, Portal};
	// The desktop's service begun anew knows nothing of what the one before it was asked, and one that is gone holds nothing.
	watcher_.setConnection(bus_);
	watcher_.setWatchMode(QDBusServiceWatcher::WatchForOwnerChange);
	for (const Place& p : kPlaces) watcher_.addWatchedService(QLatin1String(p.service));
	connect(&watcher_, &QDBusServiceWatcher::serviceOwnerChanged, this, [this](const QString& name, const QString&, const QString& now) {
		if (!wanted_ || (way_ >= 0 ? name != QLatin1String(kPlaces[way_].service) : now.isEmpty())) return;
		way_ = -1;
		++turn_;
		ask(0);
	});
}

AwakeOnTheBus::~AwakeOnTheBus() { release(); }

void AwakeOnTheBus::hold(const QString& why) {
	release();
	why_ = why;
	wanted_ = true;
	ask(0);
}

void AwakeOnTheBus::release() {
	++turn_;
	wanted_ = false;
	if (way_ >= 0) letGo(Way(way_), key_);
	way_ = -1;
}

void AwakeOnTheBus::ask(int nth) {
	if (nth >= ways_.size()) return;          // (nobody here to ask)
	const Way way = ways_[nth];
	const QString app = QStringLiteral(ARIETTA_APP_ID);
	QDBusMessage m = call(way, "Inhibit");
	if (way == PowerManagement) m << app << why_;
	else if (way == SessionManager) m << app << 0u << why_ << kSleep;
	else m << QString() << kSleep << QVariantMap{{QStringLiteral("reason"), why_}};
	auto* answer = new QDBusPendingCallWatcher(bus_.asyncCall(m), this);
	connect(answer, &QDBusPendingCallWatcher::finished, this, [this, nth, way, turn = turn_](QDBusPendingCallWatcher* w) {
		w->deleteLater();
		const QDBusMessage reply = w->reply();
		if (reply.type() != QDBusMessage::ReplyMessage || reply.arguments().isEmpty()) {
			if (turn == turn_) ask(nth + 1);
			return;
		}
		const QVariant key = reply.arguments().constFirst();
		if (turn != turn_) return letGo(way, key);       // the music stopped meanwhile
		way_ = way;
		key_ = key;
	});
}

void AwakeOnTheBus::letGo(Way way, const QVariant& key) {
	QDBusMessage m;
	if (way == Portal) {
		m = QDBusMessage::createMethodCall(QLatin1String(kPlaces[way].service), key.value<QDBusObjectPath>().path(), QStringLiteral("org.freedesktop.portal.Request"), QStringLiteral("Close"));
		m.setAutoStartService(false);
	} else {
		m = call(way, way == PowerManagement ? "UnInhibit" : "Uninhibit");
		m << key.toUInt();
	}
	bus_.send(m);
}
