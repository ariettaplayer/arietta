// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/stay_awake.h"

#include "app/playback.h"

#ifdef _WIN32
#include <windows.h>
#elif ARIETTA_HAVE_QTDBUS
#include "app/awake_bus.h"
#endif

StayAwake::StayAwake(Playback* playback, std::unique_ptr<AwakeHold> hold, QObject* parent) : QObject(parent), playback_(playback), hold_(std::move(hold)) {
	later_.setSingleShot(true);
	later_.setInterval(5000);
	connect(&later_, &QTimer::timeout, this, &StayAwake::letGo);
	for (auto changed : {&Playback::trackChanged, &Playback::statusChanged}) connect(playback, changed, this, &StayAwake::look);
	connect(playback, &Playback::settingChanged, this, [this](const QString& name) {
		if (name != QLatin1String("stayAwake")) return;
		if (wanted()) look();
		else letGo();
	});
	look();
}

StayAwake::~StayAwake() { letGo(); }

bool StayAwake::wanted() const { return playback_->playing() && !playback_->paused() && playback_->setting(QStringLiteral("stayAwake"), true).toBool(); }

void StayAwake::look() {
	if (!wanted()) {
		if (held_ && !later_.isActive()) later_.start();
		return;
	}
	later_.stop();
	if (held_ || !hold_) return;
	held_ = true;
	hold_->hold(tr("Music is playing"));
}

void StayAwake::letGo() {
	later_.stop();
	if (held_) hold_->release();
	held_ = false;
}

#ifdef _WIN32
namespace {
// `powercfg /requests` names Arietta and the reason while it holds.
class WindowsHold : public AwakeHold {
public:
	~WindowsHold() override { release(); }
	void hold(const QString& why) override {
		release();
		std::wstring words = why.toStdWString();
		REASON_CONTEXT reason{};
		reason.Version = POWER_REQUEST_CONTEXT_VERSION;
		reason.Flags = POWER_REQUEST_CONTEXT_SIMPLE_STRING;
		reason.Reason.SimpleReasonString = words.data();
		request_ = PowerCreateRequest(&reason);
		// (Not PowerRequestDisplayRequired: the screen may go dark.)
		if (request_ != INVALID_HANDLE_VALUE && !PowerSetRequest(request_, PowerRequestSystemRequired)) release();
	}
	void release() override {
		if (request_ != INVALID_HANDLE_VALUE) CloseHandle(request_);      // (which ends the request)
		request_ = INVALID_HANDLE_VALUE;
	}

private:
	HANDLE request_ = INVALID_HANDLE_VALUE;
};
}  // namespace
std::unique_ptr<AwakeHold> system_awake_hold() { return std::make_unique<WindowsHold>(); }
#elif ARIETTA_HAVE_QTDBUS
std::unique_ptr<AwakeHold> system_awake_hold() {
	const QDBusConnection bus = QDBusConnection::sessionBus();
	return bus.isConnected() ? std::make_unique<AwakeOnTheBus>(bus) : nullptr;
}
#else
std::unique_ptr<AwakeHold> system_awake_hold() { return nullptr; }
#endif
