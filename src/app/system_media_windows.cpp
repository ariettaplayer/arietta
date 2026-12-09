// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// Windows' media controls (SystemMediaTransportControls) for a desktop program: had for the
// program's window through ISystemMediaTransportControlsInterop, which is how a program that is
// not a store app gets them. Through them come the keyboard's media keys (also while another
// window has the keys), and they show what plays in the overlay of the media and volume keys,
// in the quick settings and on the lock screen.
#include "app/system_media.h"

#include <windows.h>
// MinGW-w64's windows.foundation.h declares IReference<boolean> and IReference<UINT8>, both
// IReference<unsigned char> there, and so fails wherever it is included in C++. Nothing here
// uses the first.
#define ____FIReference_1_boolean_INTERFACE_DEFINED__
#include <roapi.h>
#include <systemmediatransportcontrolsinterop.h>
#include <windows.media.h>
#include <windows.storage.streams.h>
#include <winstring.h>
#include <wrl/client.h>

#include <QMetaObject>
#include <QPointer>

#include <atomic>
#include <cmath>
#include <functional>
#include <mutex>

namespace {

using Microsoft::WRL::ComPtr;
using namespace ABI::Windows::Media;
using ABI::Windows::Foundation::TimeSpan;
namespace Streams = ABI::Windows::Storage::Streams;

// A string of the Windows Runtime made from ours, for as long as it lives.
class Text {
public:
	explicit Text(const QString& text) {
		const std::wstring w = text.toStdWString();
		if (FAILED(WindowsCreateString(w.c_str(), (UINT32)w.size(), &h_))) h_ = nullptr;
	}
	~Text() { WindowsDeleteString(h_); }
	Text(const Text&) = delete;
	Text& operator=(const Text&) = delete;
	operator HSTRING() const { return h_; }

private:
	HSTRING h_ = nullptr;
};

TimeSpan span(double seconds) { return TimeSpan{(INT64)std::llround(std::max(0.0, seconds) * 1e7)}; }

// Who is told what was pressed: the events come on threads of the system's, and the object they
// go to may be gone by then (the panel lets go of it first).
struct Asks {
	std::mutex mutex;
	QObject* to = nullptr;
	void press(int button) {
		std::lock_guard lock(mutex);
		if (to) QMetaObject::invokeMethod(to, "press", Qt::QueuedConnection, Q_ARG(int, button));
	}
	void seek(double seconds) {
		std::lock_guard lock(mutex);
		if (to) QMetaObject::invokeMethod(to, "seekTo", Qt::QueuedConnection, Q_ARG(double, seconds));
	}
};

// A handler of one of the controls' events: a COM object of our own (an agile one, since the
// controls call it on their own threads).
template <class Interface, class Args>
class Handler : public Interface {
public:
	explicit Handler(std::function<void(Args*)> act) : act_(std::move(act)) {}
	HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** out) override {
		if (!out) return E_POINTER;
		if (id == IID_IUnknown || id == IID_IAgileObject || id == __uuidof(Interface)) {
			*out = static_cast<Interface*>(this);
			AddRef();
			return S_OK;
		}
		*out = nullptr;
		return E_NOINTERFACE;
	}
	ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }
	ULONG STDMETHODCALLTYPE Release() override {
		const ULONG left = --refs_;
		if (left == 0) delete this;
		return left;
	}
	HRESULT STDMETHODCALLTYPE Invoke(ISystemMediaTransportControls*, Args* args) override {
		if (args) act_(args);
		return S_OK;
	}

private:
	virtual ~Handler() = default;
	std::atomic<ULONG> refs_{1};
	std::function<void(Args*)> act_;
};

using ButtonHandler = ABI::Windows::Foundation::ITypedEventHandler<SystemMediaTransportControls*, SystemMediaTransportControlsButtonPressedEventArgs*>;
using PlaceHandler = ABI::Windows::Foundation::ITypedEventHandler<SystemMediaTransportControls*, PlaybackPositionChangeRequestedEventArgs*>;

class WindowsPanel : public SystemMediaPanel {
public:
	static std::unique_ptr<WindowsPanel> make(HWND window, QObject* to) {
		std::unique_ptr<WindowsPanel> panel(new WindowsPanel);
		ComPtr<ISystemMediaTransportControlsInterop> interop;
		if (FAILED(RoGetActivationFactory(Text(QStringLiteral("Windows.Media.SystemMediaTransportControls")), __uuidof(ISystemMediaTransportControlsInterop), &interop)))
			return nullptr;
		if (FAILED(interop->GetForWindow(window, __uuidof(ISystemMediaTransportControls), &panel->controls_)) || !panel->controls_) return nullptr;
		panel->controls_.As(&panel->controls2_);   // Windows 10 has it; without it, no time line
		if (FAILED(panel->controls_->get_DisplayUpdater(&panel->display_))) return nullptr;
		panel->asks_->to = to;
		auto asks = panel->asks_;
		ComPtr<ButtonHandler> buttons;
		buttons.Attach(new Handler<ButtonHandler, ISystemMediaTransportControlsButtonPressedEventArgs>([asks](ISystemMediaTransportControlsButtonPressedEventArgs* args) {
			SystemMediaTransportControlsButton button;
			if (FAILED(args->get_Button(&button))) return;
			switch (button) {
			case SystemMediaTransportControlsButton_Play: asks->press(Play); break;
			case SystemMediaTransportControlsButton_Pause: asks->press(Pause); break;
			case SystemMediaTransportControlsButton_Stop: asks->press(Stop); break;
			case SystemMediaTransportControlsButton_Next: asks->press(Next); break;
			case SystemMediaTransportControlsButton_Previous: asks->press(Previous); break;
			default: break;
			}
		}));
		if (FAILED(panel->controls_->add_ButtonPressed(buttons.Get(), &panel->buttons_token_))) return nullptr;
		panel->have_buttons_ = true;
		if (panel->controls2_) {
			ComPtr<PlaceHandler> place;
			place.Attach(new Handler<PlaceHandler, IPlaybackPositionChangeRequestedEventArgs>([asks](IPlaybackPositionChangeRequestedEventArgs* args) {
				TimeSpan at;
				if (SUCCEEDED(args->get_RequestedPlaybackPosition(&at))) asks->seek((double)at.Duration / 1e7);
			}));
			panel->have_place_ = SUCCEEDED(panel->controls2_->add_PlaybackPositionChangeRequested(place.Get(), &panel->place_token_));
		}
		panel->controls_->put_IsEnabled(true);
		return panel;
	}

	~WindowsPanel() override {
		{
			std::lock_guard lock(asks_->mutex);
			asks_->to = nullptr;
		}
		if (have_buttons_) controls_->remove_ButtonPressed(buttons_token_);
		if (have_place_) controls2_->remove_PlaybackPositionChangeRequested(place_token_);
		if (display_) {
			display_->ClearAll();
			display_->Update();
		}
		if (controls_) {
			controls_->put_PlaybackStatus(MediaPlaybackStatus_Closed);
			controls_->put_IsEnabled(false);
		}
	}

	void show(const SystemMediaState& now, int changed) override {
		if (changed & Status) {
			// Both while there is anything to play, whatever the state, as other players have it:
			// the key that plays and pauses is one key, and Windows starts its own player at it
			// where it finds the half it would send switched off.
			controls_->put_IsPlayEnabled(now.can_go);
			controls_->put_IsPauseEnabled(now.can_go);
			controls_->put_IsStopEnabled(now.status != SystemMediaState::Stopped);
			controls_->put_IsNextEnabled(now.can_go);
			controls_->put_IsPreviousEnabled(now.can_go);
			controls_->put_PlaybackStatus(now.status == SystemMediaState::Playing ? MediaPlaybackStatus_Playing
			                              : now.status == SystemMediaState::Paused ? MediaPlaybackStatus_Paused
			                              : now.can_go                             ? MediaPlaybackStatus_Stopped
			                                                                       : MediaPlaybackStatus_Closed);
		}
		if (changed & Track) track(now);
		if ((changed & Timeline) && controls2_) timeline(now);
	}

private:
	WindowsPanel() = default;

	void track(const SystemMediaState& now) {
		if (now.entry <= 0) {
			display_->ClearAll();
			display_->Update();
			return;
		}
		display_->put_Type(MediaPlaybackType_Music);
		ComPtr<IMusicDisplayProperties> music;
		if (SUCCEEDED(display_->get_MusicProperties(&music)) && music) {
			music->put_Title(Text(now.title));
			music->put_Artist(Text(now.artist));
			ComPtr<IMusicDisplayProperties2> more;
			if (SUCCEEDED(music.As(&more))) more->put_AlbumTitle(Text(now.album));
		}
		display_->put_Thumbnail(picture(now.picture).Get());
		display_->Update();
	}

	// The album's picture as the controls take it: a stream of the file. The function that
	// makes one is looked for when it is first needed; Wine (11.23) has it only as a stand-in that
	// ends the program when it is called, so under Wine the controls show no picture.
	static ComPtr<Streams::IRandomAccessStreamReference> picture(const QString& file) {
		using StreamOnFile = HRESULT(WINAPI*)(PCWSTR, DWORD, REFIID, void**);
		static const StreamOnFile stream_on_file = []() -> StreamOnFile {
			const HMODULE nt = GetModuleHandleW(L"ntdll.dll");
			if (nt && GetProcAddress(nt, "wine_get_version")) return nullptr;
			const HMODULE shcore = LoadLibraryW(L"shcore.dll");
			return shcore ? reinterpret_cast<StreamOnFile>(reinterpret_cast<void*>(GetProcAddress(shcore, "CreateRandomAccessStreamOnFile"))) : nullptr;
		}();
		ComPtr<Streams::IRandomAccessStreamReference> ref;
		if (file.isEmpty() || !stream_on_file) return ref;
		ComPtr<Streams::IRandomAccessStream> stream;
		const std::wstring path = file.toStdWString();
		if (FAILED(stream_on_file(path.c_str(), 0 /* FileAccessMode_Read */, __uuidof(Streams::IRandomAccessStream), &stream))) return ref;
		ComPtr<Streams::IRandomAccessStreamReferenceStatics> make;
		if (FAILED(RoGetActivationFactory(Text(QStringLiteral("Windows.Storage.Streams.RandomAccessStreamReference")), __uuidof(Streams::IRandomAccessStreamReferenceStatics), &make)))
			return ref;
		make->CreateFromStream(stream.Get(), &ref);
		return ref;
	}

	void timeline(const SystemMediaState& now) {
		controls2_->put_PlaybackRate(now.rate);
		ComPtr<IInspectable> made;
		if (FAILED(RoActivateInstance(Text(QStringLiteral("Windows.Media.SystemMediaTransportControlsTimelineProperties")), &made))) return;
		ComPtr<ISystemMediaTransportControlsTimelineProperties> line;
		if (FAILED(made.As(&line))) return;
		line->put_StartTime(span(0));
		line->put_MinSeekTime(span(0));
		line->put_EndTime(span(now.duration));
		line->put_MaxSeekTime(span(now.can_seek ? now.duration : 0));
		line->put_Position(span(std::min(now.position, now.duration)));
		controls2_->UpdateTimelineProperties(line.Get());
	}

	ComPtr<ISystemMediaTransportControls> controls_;
	ComPtr<ISystemMediaTransportControls2> controls2_;
	ComPtr<ISystemMediaTransportControlsDisplayUpdater> display_;
	std::shared_ptr<Asks> asks_ = std::make_shared<Asks>();
	EventRegistrationToken buttons_token_{}, place_token_{};
	bool have_buttons_ = false, have_place_ = false;
};

}   // namespace

std::unique_ptr<SystemMediaPanel> system_media_panel(quintptr window, QObject* asks) {
	if (!window) return nullptr;
	return WindowsPanel::make(reinterpret_cast<HWND>(window), asks);
}
