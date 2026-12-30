// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/desktop.h"
#include "app/app_folders.h"
#include "app/window_place.h"

#include <QAction>
#include <QCoreApplication>
#include <QGuiApplication>
#include <QIcon>
#include <QMenu>
#include <QPlatformSurfaceEvent>
#include <QQuickWindow>
#include <QSystemTrayIcon>

#include "app/playback.h"
#if ARIETTA_HAVE_QTDBUS
#include <QDBusConnection>

#include "app/notes.h"
#endif

Desktop::Desktop(Playback* playback, bool live, QObject* parent) : QObject(parent), playback_(playback), live_(live) {
	tray_look_.setSingleShot(true);
	tray_look_.setInterval(3000);
	connect(&tray_look_, &QTimer::timeout, this, [this] {
		++tray_looks_;
		applyTray();
		if (icon_) emit changed();
	});
#if ARIETTA_HAVE_QTDBUS
	if (live_ && QDBusConnection::sessionBus().isConnected()) {
		notes_ = new TrackNotes(playback, QDBusConnection::sessionBus(), this);
		notes_->setInFront([this] {
			const QQuickWindow* w = shownWindow();
			return w && w->isVisible() && w->isActive();
		});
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
bool Desktop::trayPossible() const { return tray_question_ ? tray_question_() : live_ && QSystemTrayIcon::isSystemTrayAvailable(); }

void Desktop::askForTray(std::function<bool()> question, int look_every_ms) {
	tray_question_ = std::move(question);
	tray_look_.setInterval(look_every_ms);
	applyTray();
}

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

bool Desktop::miniAbove() const { return playback_->setting(QStringLiteral("miniAbove"), false).toBool(); }

// Where Qt can ask the system to keep a window above the others. Wayland has no such request: the
// desktop alone decides (its window menu has it), and the offscreen platform has no others.
bool Desktop::abovePossible() const {
	const QString platform = QGuiApplication::platformName();
	return platform == QLatin1String("xcb") || platform == QLatin1String("windows") || platform == QLatin1String("cocoa");
}

void Desktop::setMiniAbove(bool on) {
	if (on == miniAbove()) return;
	playback_->setSetting(QStringLiteral("miniAbove"), on);
	applyAbove();
	emit changed();
}

void Desktop::applyAbove() {
	if (!mini_.window || !abovePossible()) return;
	const bool on = miniAbove();
	// (Taken by a window that is shown too: X11's window manager is told, Windows sets it at once.)
	if (mini_.window->flags().testFlag(Qt::WindowStaysOnTopHint) != on) mini_.window->setFlag(Qt::WindowStaysOnTopHint, on);
}

void Desktop::watch(Watched& w, QQuickWindow* window, bool placed) {
	w.window = window;
	if (!window) return;
	window->installEventFilter(this);   // its frame's colours when it is made
	w.normal = window->geometry();
	w.placed = placed;
	w.note.setSingleShot(true);
	w.note.setInterval(250);
	connect(&w.note, &QTimer::timeout, this, [&w] {
		if (!w.window || w.window->visibility() != QWindow::Windowed) return;
		w.normal = w.window->geometry();
		w.placed = !QGuiApplication::platformName().startsWith(QLatin1String("wayland"));
	});
	const auto moved = [&w] { w.note.start(); };
	connect(window, &QWindow::xChanged, this, moved);
	connect(window, &QWindow::yChanged, this, moved);
	connect(window, &QWindow::widthChanged, this, moved);
	connect(window, &QWindow::heightChanged, this, moved);
	connect(window, &QWindow::visibilityChanged, this, [&w](QWindow::Visibility v) {
		if (v == QWindow::Windowed || v == QWindow::Maximized || v == QWindow::FullScreen) w.shown_as = v;
		if (v == QWindow::Windowed || v == QWindow::Maximized) w.maximized = v == QWindow::Maximized;
		w.note.start();
	});
}

void Desktop::setWindow(QQuickWindow* window, bool placed, bool maximized) {
	watch(full_, window, placed);
	if (maximized) {
		full_.shown_as = QWindow::Maximized;
		full_.maximized = true;
	}
}

void Desktop::setMiniWindow(QQuickWindow* window, bool placed) {
	watch(mini_, window, placed);
	applyAbove();
}

void Desktop::setFrameColours(const QColor& ground, const QColor& text, const QColor& quiet, const QColor& edge, bool light, bool system) {
	const FrameColours now{ground, text, quiet, edge, light, system};
	if (now == frame_) return;
	frame_ = now;
	if (!live_) return;
	dress_program(frame_, cache_folder());
	for (const Watched* w : {&full_, &mini_})
		if (w->window) dress_window(w->window, frame_);
}

bool Desktop::eventFilter(QObject* watched, QEvent* event) {
	if (event->type() == QEvent::LanguageChange && icon_) {
		for (const auto& [action, word] : menu_words_) action->setText(tr(word));
		describe();
	}
	if (live_ && event->type() == QEvent::PlatformSurface
	    && static_cast<QPlatformSurfaceEvent*>(event)->surfaceEventType() == QPlatformSurfaceEvent::SurfaceCreated)
		dress_window(qobject_cast<QWindow*>(watched), frame_);
	return QObject::eventFilter(watched, event);
}

// Left from the whole screen, the way it was shown before that is kept.
QVariantMap Desktop::windowKept() const { return window_kept(full_.normal, full_.placed, full_.maximized); }
QVariantMap Desktop::miniKept() const { return window_kept(mini_.normal, mini_.placed, false); }

QQuickWindow* Desktop::shownWindow() const { return mini_on_ && mini_.window ? mini_.window.data() : full_.window.data(); }

void Desktop::bring(const Watched& w) {
	if (!w.window) return;
	const QWindow::Visibility now = w.window->visibility();
	if (now == QWindow::Minimized || now == QWindow::Hidden) {
		if (w.shown_as == QWindow::Maximized) w.window->showMaximized();
		else if (w.shown_as == QWindow::FullScreen) w.window->showFullScreen();
		else w.window->showNormal();
	}
	w.window->raise();
	w.window->requestActivate();
}

void Desktop::start(std::optional<bool> mini) {
	mini_on_ = mini.value_or(playback_->setting(QStringLiteral("mini"), false).toBool()) && mini_.window;
	const Watched& w = mini_on_ ? mini_ : full_;
	if (w.window) {
		if (w.shown_as == QWindow::Maximized) w.window->showMaximized();
		else w.window->show();
	}
	if (mini_action_) mini_action_->setChecked(mini_on_);
	emit changed();
}

void Desktop::setMini(bool on) {
	if (on && !mini_.window) return;
	if (on == mini_on_) {
		showWindow();
		return;
	}
	QQuickWindow* before = shownWindow();
	mini_on_ = on;
	playback_->setSetting(QStringLiteral("mini"), on);
	// The new one first, while the program still has the keys (a desktop gives them to a new
	// window only then), and the other away in the same step: the two are never both on the
	// screen, and the program never without a window.
	bring(on ? mini_ : full_);
	if (before && before != shownWindow()) before->hide();
	if (mini_action_) mini_action_->setChecked(on);
	emit changed();
}

void Desktop::startAgain() {
	again_ = true;
	QCoreApplication::quit();
}

void Desktop::showWindow(const QString& token) {
	// On Wayland a window comes to the front by itself only with proof that the listener
	// asked for it; Qt takes that proof from this variable when the window asks.
	if (!token.isEmpty()) qputenv("XDG_ACTIVATION_TOKEN", token.toUtf8());
	bring(mini_on_ && mini_.window ? mini_ : full_);
}

void Desktop::applyTray() {
	const bool possible = trayPossible(), wanted = tray() && possible;
	// Started with the session, Arietta may be there before the panel is: looked for again for the first minutes.
	if (tray() && !possible && (live_ || tray_question_) && tray_looks_ < 100) tray_look_.start();
	else tray_look_.stop();
	if (!wanted) {
		menu_words_.clear();
		icon_.reset();
		menu_.reset();
		play_ = nullptr;
		mini_action_ = nullptr;
		return;
	}
	if (icon_) return;
	menu_ = std::make_unique<QMenu>();
	play_ = menu_->addAction(tr("Play"), playback_, [this] { playback_->togglePause(); });
	// With their words kept, to be said in another language when that is changed.
	const auto entry = [this](const char* word, auto* of, auto what) { menu_words_.push_back({menu_->addAction(tr(word), of, what), word}); };
	entry(QT_TR_NOOP("Next"), playback_, [this] { playback_->next(); });
	entry(QT_TR_NOOP("Previous"), playback_, [this] { playback_->previous(); });
	menu_->addSeparator();
	entry(QT_TR_NOOP("Show Arietta"), this, [this] { showWindow(); });
	mini_action_ = menu_->addAction(tr("Mini player"));
	menu_words_.push_back({mini_action_, QT_TR_NOOP("Mini player")});
	mini_action_->setCheckable(true);
	mini_action_->setChecked(mini_on_);
	connect(mini_action_, &QAction::triggered, this, [this](bool on) {
		setMini(on);
		mini_action_->setChecked(mini_on_);
	});
	// As from the window: asked first where a rip or writing files would end (Main.qml's quitAsked).
	entry(QT_TR_NOOP("Quit"), qApp, [this] {
		if (!full_.window || !QMetaObject::invokeMethod(full_.window, "quitAsked")) QCoreApplication::quit();
	});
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
			QQuickWindow* w = shownWindow();
			if (w && w->isVisible() && w->isActive()) w->hide();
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
