// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// A Linux or BSD desktop asked over the session bus not to go to sleep by itself (stay_awake.h).
// Three ways, the first that answers is taken:
// - org.freedesktop.PowerManagement.Inhibit: KDE Plasma, Xfce. It is about sleep alone.
// - org.gnome.SessionManager: GNOME, Cinnamon, MATE; with the flag for sleep, not the one for an
//   idle session, which would keep the screen on.
// - org.freedesktop.portal.Inhibit, the desktop's portal: the only one a Flatpak may ask, and so
//   the first one there; the same flag.
// (logind's "idle" lock is not one of them: programs that watch it keep the screen on for it, and
// its "sleep" lock refuses the listener's own wish.)
#include <QDBusConnection>
#include <QDBusServiceWatcher>
#include <QObject>
#include <QString>
#include <QVariant>

#include "app/stay_awake.h"

class QDBusMessage;

class AwakeOnTheBus : public QObject, public AwakeHold {
	Q_OBJECT
public:
	explicit AwakeOnTheBus(const QDBusConnection& bus, bool portal_first = in_a_flatpak());
	~AwakeOnTheBus() override;
	void hold(const QString& why) override;
	void release() override;
	static bool in_a_flatpak();

private:
	enum Way { PowerManagement, SessionManager, Portal };
	void ask(int nth);
	void letGo(Way way, const QVariant& key);
	QDBusConnection bus_;
	QDBusServiceWatcher watcher_;
	QList<Way> ways_;
	QString why_;
	quint64 turn_ = 0;          // another with every hold and release: an answer to an older one is let go of at once
	bool wanted_ = false;
	int way_ = -1;              // the one that holds, and what it gave to let go with
	QVariant key_;
};
