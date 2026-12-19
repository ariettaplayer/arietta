// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/frame_colours.h"

#include <QCoreApplication>
#include <QDir>
#include <QEvent>
#include <QFileInfo>
#include <QGuiApplication>
#include <QSaveFile>
#include <QStyleHints>
#include <QWindow>

#ifdef _WIN32
#include <windows.h>
#include <dwmapi.h>
#endif

namespace {

QString rgb(const QColor& c) { return QStringLiteral("%1,%2,%3").arg(c.red()).arg(c.green()).arg(c.blue()); }

#ifndef _WIN32
bool on_plasma() {
	for (const QByteArray& desktop : qgetenv("XDG_CURRENT_DESKTOP").split(':'))
		if (desktop == "KDE") return true;
	return false;
}
#endif

}  // namespace

QString kde_colour_scheme(const FrameColours& c) {
	const QString ground = rgb(c.ground), text = rgb(c.text), quiet = rgb(c.quiet), edge = rgb(c.edge);
	QString s = QStringLiteral("[General]\nColorScheme=Arietta\nName=Arietta\n\n");
	// The bar's colours (KWin's decoration palette reads the header's), and the window's, from
	// which KWin makes the rest of the decoration's palette.
	for (const QString& group : {QStringLiteral("Colors:Header"), QStringLiteral("Colors:Window")}) {
		s += QStringLiteral("[%1]\nBackgroundNormal=%2\nBackgroundAlternate=%2\nForegroundNormal=%3\nForegroundInactive=%4\n"
		                    "DecorationFocus=%5\nDecorationHover=%5\n\n")
		         .arg(group, ground, text, quiet, edge);
	}
	s += QStringLiteral("[Colors:Header][Inactive]\nBackgroundNormal=%1\nBackgroundAlternate=%1\nForegroundNormal=%2\n\n").arg(ground, quiet);
	// Before Plasma 5.23.
	s += QStringLiteral("[WM]\nactiveBackground=%1\nactiveBlend=%1\nactiveForeground=%2\ninactiveBackground=%1\ninactiveBlend=%1\n"
	                    "inactiveForeground=%3\nframe=%4\ninactiveFrame=%4\n")
	         .arg(ground, text, quiet, edge);
	return s;
}

void dress_program(const FrameColours& c, const QString& folder) {
	if (!c.ground.isValid()) return;
#ifdef _WIN32
	(void)folder;
	// Asked only when it changes: each asking makes Qt read the system's colours anew.
	static Qt::ColorScheme asked = Qt::ColorScheme::Unknown;
	const Qt::ColorScheme want = c.system ? Qt::ColorScheme::Unknown : c.light ? Qt::ColorScheme::Light : Qt::ColorScheme::Dark;
	if (want == asked) return;
	asked = want;
	QGuiApplication::styleHints()->setColorScheme(want);
#else
	const QString platform = QGuiApplication::platformName();
	if (folder.isEmpty() || !on_plasma() || !(platform.startsWith(QLatin1String("wayland")) || platform == QLatin1String("xcb"))) return;
	const QString path = QDir(folder).filePath(QStringLiteral("frame-%1-%2-%3-%4.colors")
	                                               .arg(c.ground.name().mid(1), c.text.name().mid(1), c.quiet.name().mid(1), c.edge.name().mid(1)));
	if (!QFileInfo::exists(path)) {
		QDir().mkpath(folder);
		QSaveFile file(path);
		if (!file.open(QIODevice::WriteOnly)) return;
		file.write(kde_colour_scheme(c).toUtf8());
		if (!file.commit()) return;
	}
	if (qApp->property("KDE_COLOR_SCHEME_PATH").toString() == path) return;
	qApp->setProperty("KDE_COLOR_SCHEME_PATH", path);
	// What makes KDE's platform plugin hand the scheme to KWin for the windows there are (a window
	// made later gets it when it is made). Qt passes it on to the windows, whose palette has not
	// changed.
	QEvent changed(QEvent::ApplicationPaletteChange);
	QCoreApplication::sendEvent(qApp, &changed);
#endif
}

void dress_window(QWindow* window, const FrameColours& c) {
#ifdef _WIN32
	if (!window || !window->handle() || !c.ground.isValid()) return;
	const HWND hwnd = reinterpret_cast<HWND>(window->winId());
	const auto put = [hwnd](DWORD what, const QColor& colour) {
		const COLORREF value = RGB(colour.red(), colour.green(), colour.blue());
		DwmSetWindowAttribute(hwnd, what, &value, sizeof value);   // refused before Windows 11: its bar stays Qt's
	};
	put(DWMWA_CAPTION_COLOR, c.ground);
	put(DWMWA_TEXT_COLOR, c.text);
	put(DWMWA_BORDER_COLOR, c.edge);
#else
	(void)window;
	(void)c;
#endif
}
