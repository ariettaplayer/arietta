// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/desktop.h"
#include "app/window_place.h"

#include <QAction>
#include <QCoreApplication>
#include <QGuiApplication>
#include <QIcon>
#include <QMenu>
#include <QQuickWindow>
#include <QSystemTrayIcon>

#include "app/playback.h"
#if ARIETTA_HAVE_QTDBUS
#include <QDBusConnection>

#include "app/notes.h"
#endif

Desktop::Desktop(Playback* playback, bool live, QObject* parent) : QObject(parent), playback_(playback), live_(live) {
#if ARIETTA_HAVE_QTDBUS
	if (live_ && QDBusConnection::sessionBus().isConnected()) {
		notes_ = new TrackNotes(playback, QDBusConnection::sessionBus(), this);
		notes_->setInFront([this] { return window_ && window_->isVisible() && window_->isActive(); });
		notes_->setOwnPicture(QGuiApplication::windowIcon().pixmap(128, 128).toImage());
		notes_->setEnabled(notes());
	}
#endif
	connect(playback, &Playback::trackChanged, this, &Desktop::describe);
	connect(playback, &Playback::statusChanged, this, &Desktop::describe);
	applyTray();
}

Desktop::~Desktop() = default;

bool Desktop::notes() const { return playback_->setting(QStringLiteral("notes"), false).toBool(); }
bool Desktop::tray() const { return playback_->setting(QStringLiteral("tray"), false).toBool(); }
bool Desktop::keepRunning() const { return playback_->setting(QStringLiteral("keepRunning"), false).toBool(); }
bool Desktop::trayPossible() const { return live_ && QSystemTrayIcon::isSystemTrayAvailable(); }

void Desktop::setNotes(bool on) {
	if (on == notes()) return;
	playback_->setSetting(QStringLiteral("notes"), on);
#if ARIETTA_HAVE_QTDBUS
	if (notes_) {
		notes_->setEnabled(on);
		notes_->showOne();          // switched on by the listener: one at once, so that they see it
	}
#endif
	emit changed();
}

void Desktop::setTray(bool on) {
	if (on == tray()) return;
	playback_->setSetting(QStringLiteral("tray"), on);
	applyTray();
	emit changed();
}

void Desktop::setKeepRunning(bool on) {
	if (on == keepRunning()) return;
	playback_->setSetting(QStringLiteral("keepRunning"), on);
	emit changed();
}

void Desktop::setWindow(QQuickWindow* window, bool placed) {
	window_ = window;
	if (!window) return;
	normal_ = window->geometry();
	placed_ = placed;
	note_place_.setSingleShot(true);
	note_place_.setInterval(250);
	connect(&note_place_, &QTimer::timeout, this, [this] {
		if (!window_ || window_->visibility() != QWindow::Windowed) return;
		normal_ = window_->geometry();
		placed_ = !QGuiApplication::platformName().startsWith(QLatin1String("wayland"));
	});
	const auto moved = [this] { note_place_.start(); };
	connect(window, &QWindow::xChanged, this, moved);
	connect(window, &QWindow::yChanged, this, moved);
	connect(window, &QWindow::widthChanged, this, moved);
	connect(window, &QWindow::heightChanged, this, moved);
	connect(window, &QWindow::visibilityChanged, this, [this](QWindow::Visibility v) {
		if (v == QWindow::Windowed || v == QWindow::Maximized || v == QWindow::FullScreen) shown_as_ = v;
		note_place_.start();
	});
}

QVariantMap Desktop::windowKept() const { return window_kept(normal_, placed_, shown_as_ == QWindow::Maximized); }

void Desktop::startAgain() {
	again_ = true;
	QCoreApplication::quit();
}

void Desktop::showWindow(const QString& token) {
	if (!window_) return;
	// On Wayland a window comes to the front by itself only with proof that the listener
	// asked for it; Qt takes that proof from this variable when the window asks.
	if (!token.isEmpty()) qputenv("XDG_ACTIVATION_TOKEN", token.toUtf8());
	const QWindow::Visibility now = window_->visibility();
	if (now == QWindow::Minimized || now == QWindow::Hidden) {
		if (shown_as_ == QWindow::Maximized) window_->showMaximized();
		else if (shown_as_ == QWindow::FullScreen) window_->showFullScreen();
		else window_->showNormal();
	}
	window_->raise();
	window_->requestActivate();
}

void Desktop::applyTray() {
	const bool wanted = tray() && trayPossible();
	if (!wanted) {
		icon_.reset();
		menu_.reset();
		play_ = nullptr;
		return;
	}
	if (icon_) return;
	menu_ = std::make_unique<QMenu>();
	play_ = menu_->addAction(tr("Play"), playback_, [this] { playback_->togglePause(); });
	menu_->addAction(tr("Next"), playback_, [this] { playback_->next(); });
	menu_->addAction(tr("Previous"), playback_, [this] { playback_->previous(); });
	menu_->addSeparator();
	menu_->addAction(tr("Show Arietta"), this, [this] { showWindow(); });
	menu_->addAction(tr("Quit"), qApp, [] { QCoreApplication::quit(); });
	// The mark in one colour where the desktop's icons have it (it then follows light and
	// dark panels), the app's own icon otherwise.
	QIcon picture = QIcon::fromTheme(QStringLiteral(ARIETTA_APP_ID "-symbolic"));
	if (picture.isNull()) picture = QIcon::fromTheme(QStringLiteral(ARIETTA_APP_ID));
	if (picture.isNull()) picture = QGuiApplication::windowIcon();
	icon_ = std::make_unique<QSystemTrayIcon>(picture);
	icon_->setContextMenu(menu_.get());
	connect(icon_.get(), &QSystemTrayIcon::activated, this, [this](QSystemTrayIcon::ActivationReason reason) {
		if (reason == QSystemTrayIcon::MiddleClick) {
			playback_->togglePause();
		} else if (reason == QSystemTrayIcon::Trigger || reason == QSystemTrayIcon::DoubleClick) {
			if (window_ && window_->isVisible() && window_->isActive()) window_->hide();
			else showWindow();
		}
	});
	describe();
	icon_->show();
}

void Desktop::describe() {
	if (!icon_) return;
	const bool sounding = playback_->playing() && !playback_->paused();
	if (play_) play_->setText(sounding ? tr("Pause") : tr("Play"));
	QString says = QStringLiteral("Arietta");
	if (playback_->playing() || playback_->waiting()) {
		says = playback_->title();
		if (!playback_->artist().isEmpty()) says += QStringLiteral(" · ") + playback_->artist();
		if (!sounding) says += QLatin1Char(' ') + (playback_->playing() ? tr("(paused)") : tr("(stopped)"));
	}
	icon_->setToolTip(says);
}
