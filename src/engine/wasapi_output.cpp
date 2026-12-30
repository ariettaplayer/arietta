// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/wasapi_output.h"
#include "engine/stall_watch.h"
#include "engine/exclusive_open.h"
#include "engine/float_samples.h"

#include <windows.h>
#include <audioclient.h>
#include <audiopolicy.h>
#include <avrt.h>
#include <endpointvolume.h>
#include <mmdeviceapi.h>
#include <mmreg.h>
#include <propidl.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <future>
#include <map>
#include <optional>
#include <set>

namespace arietta {

namespace {

// Kept here rather than taken from the headers' GUID definitions, which want initguid.h and a
// library of their own depending on the tool chain.
const GUID kSubtypePcm = {0x00000001, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};
const GUID kSubtypeFloat = {0x00000003, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};
const PROPERTYKEY kFriendlyName = {{0xa45c254e, 0xdf1c, 0x4efd, {0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0}}, 14};
const PROPERTYKEY kEnumeratorName = {{0xa45c254e, 0xdf1c, 0x4efd, {0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0}}, 24};
const PROPERTYKEY kFormFactor = {{0x1da5d803, 0xd492, 0x4edd, {0x8c, 0x23, 0xe0, 0xc0, 0xff, 0xee, 0x7f, 0x0e}}, 0};
const PROPERTYKEY kDisableSysFx = {{0x1da5d803, 0xd492, 0x4edd, {0x8c, 0x23, 0xe0, 0xc0, 0xff, 0xee, 0x7f, 0x0e}}, 5};
const PROPERTYKEY kEngineDeviceFormat = {{0xf19f064d, 0x082c, 0x4e27, {0xbc, 0x73, 0x68, 0x82, 0xa1, 0xbb, 0x8e, 0x4c}}, 0};
constexpr UINT kDigitalDisplay = 9;         // EndpointFormFactor: a screen or a receiver behind HDMI or DisplayPort
constexpr uint32_t kRates[] = {44100, 48000, 88200, 96000, 176400, 192000, 352800, 384000, 705600, 768000};

// A reference to a COM object, let go of at the end.
template <class T>
struct Com {
	T* p = nullptr;
	Com() = default;
	Com(const Com&) = delete;
	Com& operator=(const Com&) = delete;
	~Com() { reset(); }
	void reset() {
		if (p) p->Release();
		p = nullptr;
	}
	T** out() {
		reset();
		return &p;
	}
	void** raw() { return reinterpret_cast<void**>(out()); }
	T* operator->() const { return p; }
	explicit operator bool() const { return p != nullptr; }
};

// COM for this thread, in the multithreaded way (which the audio objects want).
struct ComScope {
	HRESULT hr;
	ComScope() : hr(CoInitializeEx(nullptr, COINIT_MULTITHREADED)) {}
	~ComScope() {
		if (SUCCEEDED(hr)) CoUninitialize();
	}
	bool ok() const { return SUCCEEDED(hr) || hr == RPC_E_CHANGED_MODE; }
};

// Runs `work` on a thread of its own with COM set up there: the caller's thread may have COM in
// another way already (a window's thread has it single-threaded).
template <class F>
void with_com(F&& work) {
	std::thread t([&] {
		ComScope com;
		if (com.ok()) work();
	});
	t.join();
}

std::wstring wide(const std::string& text) {
	if (text.empty()) return {};
	const int n = MultiByteToWideChar(CP_UTF8, 0, text.data(), (int)text.size(), nullptr, 0);
	std::wstring out((size_t)std::max(n, 0), L'\0');
	if (n > 0) MultiByteToWideChar(CP_UTF8, 0, text.data(), (int)text.size(), out.data(), n);
	return out;
}

std::string utf8(const wchar_t* text) {
	if (!text || !*text) return {};
	const int n = WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
	if (n <= 1) return {};
	std::string out((size_t)n, '\0');
	WideCharToMultiByte(CP_UTF8, 0, text, -1, out.data(), n, nullptr, nullptr);
	out.resize((size_t)n - 1);
	return out;
}

std::string khz(uint32_t rate) {
	char text[32];
	std::snprintf(text, sizeof text, "%.1f kHz", rate / 1000.0);
	return text;
}

// What went wrong, in words.
std::string hr_words(HRESULT hr) {
	switch (hr) {
	case AUDCLNT_E_DEVICE_IN_USE: return "the device is in use (another program has it to itself, or, for the exclusive way, other programs play through it)";
	case AUDCLNT_E_EXCLUSIVE_MODE_NOT_ALLOWED:
		return "Windows' sound settings do not let programs have this device to themselves (its properties, Advanced: \"Allow applications to take exclusive control of this device\")";
	case AUDCLNT_E_UNSUPPORTED_FORMAT: return "the device does not take this format";
	case AUDCLNT_E_DEVICE_INVALIDATED: return "the device is gone (unplugged, switched off or disabled?)";
	case AUDCLNT_E_RESOURCES_INVALIDATED: return "the device's settings were changed while it played";
	case AUDCLNT_E_SERVICE_NOT_RUNNING: return "Windows' audio service is not running";
	case AUDCLNT_E_ENDPOINT_CREATE_FAILED: return "Windows could not open the device";
	case AUDCLNT_E_CPUUSAGE_EXCEEDED: return "Windows' audio engine is overloaded";
	case E_OUTOFMEMORY: return "out of memory";
	case E_ACCESSDENIED: return "access denied";
	default: {
		char text[64];
		std::snprintf(text, sizeof text, "Windows reported error 0x%08lX", (unsigned long)hr);
		return text;
	}
	}
}

int64_t now_ms() {
	return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// What a device says of itself.
struct Endpoint {
	std::string id, name, enumerator;
	UINT form_factor = ~0u;
	int effects_off = -1;     // 1: Windows' sound effects are switched off for it, 0: on, -1: it does not say
	// A device on a bus (USB, HD Audio, PCI...); not one made by software ("ROOT", "SW", "SWD": virtual
	// cables, wireless displays), not Bluetooth, and not one that says nothing of itself (Wine's).
	bool hardware() const {
		return !enumerator.empty() && enumerator != "ROOT" && enumerator != "SW" && enumerator != "SWD" && !bluetooth();
	}
	bool bluetooth() const { return enumerator.rfind("BTH", 0) == 0; }
};

Endpoint read_endpoint(IMMDevice* device) {
	Endpoint e;
	LPWSTR id = nullptr;
	if (SUCCEEDED(device->GetId(&id))) {
		e.id = utf8(id);
		CoTaskMemFree(id);
	}
	Com<IPropertyStore> props;
	if (FAILED(device->OpenPropertyStore(STGM_READ, props.out()))) return e;
	const auto text = [&](const PROPERTYKEY& key) {
		PROPVARIANT v;
		PropVariantInit(&v);
		std::string out;
		if (SUCCEEDED(props->GetValue(key, &v)) && v.vt == VT_LPWSTR) out = utf8(v.pwszVal);
		PropVariantClear(&v);
		return out;
	};
	const auto number = [&](const PROPERTYKEY& key, long long fallback) {
		PROPVARIANT v;
		PropVariantInit(&v);
		long long out = fallback;
		if (SUCCEEDED(props->GetValue(key, &v))) {
			if (v.vt == VT_UI4) out = v.ulVal;
			else if (v.vt == VT_I4) out = v.lVal;
			else if (v.vt == VT_BOOL) out = v.boolVal ? 1 : 0;
		}
		PropVariantClear(&v);
		return out;
	};
	e.name = text(kFriendlyName);
	e.enumerator = text(kEnumeratorName);
	e.form_factor = (UINT)number(kFormFactor, ~0u);
	e.effects_off = (int)number(kDisableSysFx, -1);
	if (e.effects_off > 1) e.effects_off = 1;
	if (e.name.empty()) e.name = "a sound device";
	return e;
}

// A format as WASAPI describes it.
struct WaveInfo {
	bool ok = false;
	uint32_t rate = 0, channels = 0, mask = 0;
	uint32_t given_mask = 0;            // as the format had it (0: none; `mask` is then the usual one)
	unsigned bits = 0, valid = 0;
	bool is_float = false;
};

WaveInfo info_of(const WAVEFORMATEX* w) {
	WaveInfo i;
	if (!w) return i;
	i.ok = true;
	i.rate = w->nSamplesPerSec;
	i.channels = w->nChannels;
	i.bits = i.valid = w->wBitsPerSample;
	i.is_float = w->wFormatTag == WAVE_FORMAT_IEEE_FLOAT;
	if (w->wFormatTag == WAVE_FORMAT_EXTENSIBLE && w->cbSize >= 22) {
		const auto* x = reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(w);
		if (x->Samples.wValidBitsPerSample) i.valid = x->Samples.wValidBitsPerSample;
		i.mask = i.given_mask = x->dwChannelMask;
		i.is_float = IsEqualGUID(x->SubFormat, kSubtypeFloat);
	}
	if (i.mask == 0) i.mask = usual_mask(i.channels);
	return i;
}

std::string format_name(const WaveInfo& i) {
	if (i.is_float) return "F32_LE";
	if (i.bits == 32) return i.valid == 32 ? "S32_LE" : "S32_LE (" + std::to_string(i.valid) + " bits)";
	if (i.bits == 24) return "S24_3LE";
	return "S" + std::to_string(i.bits) + "_LE";
}

// The format Windows' engine opens the device with, as its settings say.
WaveInfo engine_format(IMMDevice* device) {
	WaveInfo i;
	Com<IPropertyStore> props;
	if (FAILED(device->OpenPropertyStore(STGM_READ, props.out()))) return i;
	PROPVARIANT v;
	PropVariantInit(&v);
	if (SUCCEEDED(props->GetValue(kEngineDeviceFormat, &v)) && v.vt == VT_BLOB && v.blob.cbSize >= sizeof(WAVEFORMATEX))
		i = info_of(reinterpret_cast<const WAVEFORMATEX*>(v.blob.pBlobData));
	PropVariantClear(&v);
	return i;
}

unsigned container_bits(WasapiOutput::Sample s) {
	switch (s) {
	case WasapiOutput::Sample::S16: return 16;
	case WasapiOutput::Sample::S24_3: return 24;
	default: return 32;
	}
}
unsigned valid_bits(WasapiOutput::Sample s) {
	switch (s) {
	case WasapiOutput::Sample::S16: return 16;
	case WasapiOutput::Sample::S24_3: case WasapiOutput::Sample::S32_24: return 24;
	default: return 32;
	}
}

WAVEFORMATEXTENSIBLE wave_format(WasapiOutput::Sample s, uint32_t rate, uint32_t channels, uint32_t mask) {
	WAVEFORMATEXTENSIBLE x{};
	x.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
	x.Format.nChannels = (WORD)channels;
	x.Format.nSamplesPerSec = rate;
	x.Format.wBitsPerSample = (WORD)container_bits(s);
	x.Format.nBlockAlign = (WORD)(channels * container_bits(s) / 8);
	x.Format.nAvgBytesPerSec = rate * x.Format.nBlockAlign;
	x.Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
	x.Samples.wValidBitsPerSample = (WORD)valid_bits(s);
	x.dwChannelMask = mask;
	x.SubFormat = s == WasapiOutput::Sample::F32 ? kSubtypeFloat : kSubtypePcm;
	return x;
}

// The mask for the channels of a stream: as its layout names them, else the usual one for the count.
uint32_t mask_for(const AudioFormat& fmt) {
	const uint32_t named = mask_of_layout(fmt.speakers(), fmt.channels);
	return named ? named : usual_mask(fmt.channels);
}

// The forms a driver may want a sample format in, at a rate: with the stream's channel mask; with
// none, where the device names no loudspeakers for as many channels (its engine's format has no
// mask, as a USB interface of numbered outputs says: such a driver takes only a format without
// one); with the mask of the format Windows' engine runs the device at, which its driver has taken
// already; and for two channels or one, as a plain WAVEFORMATEX (a few drivers take no other).
std::vector<WAVEFORMATEXTENSIBLE> forms_of(WasapiOutput::Sample s, uint32_t rate, uint32_t channels, uint32_t mask, const WaveInfo& mix, const WaveInfo& engine) {
	std::vector<WAVEFORMATEXTENSIBLE> forms;
	const auto add_mask = [&](uint32_t m) {
		for (const WAVEFORMATEXTENSIBLE& f : forms)
			if (f.Format.wFormatTag == WAVE_FORMAT_EXTENSIBLE && f.dwChannelMask == m) return;
		forms.push_back(wave_format(s, rate, channels, m));
	};
	add_mask(mask);
	if (mix.ok && mix.given_mask == 0 && mix.channels == channels) add_mask(0);
	if (engine.ok && engine.channels == channels) add_mask(engine.given_mask);
	if (channels <= 2 && container_bits(s) == valid_bits(s) && s != WasapiOutput::Sample::F32) {
		WAVEFORMATEXTENSIBLE plain = wave_format(s, rate, channels, 0);
		plain.Format.wFormatTag = WAVE_FORMAT_PCM;
		plain.Format.cbSize = 0;
		forms.push_back(plain);
	}
	return forms;
}

std::string form_words(const WAVEFORMATEXTENSIBLE& f) {
	char how[48];
	if (f.Format.wFormatTag == WAVE_FORMAT_PCM) std::snprintf(how, sizeof how, "plain");
	else std::snprintf(how, sizeof how, "mask 0x%X", (unsigned)f.dwChannelMask);
	return format_name(info_of(&f.Format)) + ", " + how;
}

std::string answer_words(HRESULT hr) {
	char code[16];
	std::snprintf(code, sizeof code, "0x%08lX", (unsigned long)hr);
	return hr == S_OK ? std::string("taken") : "refused, " + std::string(code);
}

// In use, not allowed or gone: said of the device, not of the format it was asked about.
bool not_about_the_format(HRESULT hr) {
	return hr == AUDCLNT_E_DEVICE_IN_USE || hr == AUDCLNT_E_EXCLUSIVE_MODE_NOT_ALLOWED || hr == AUDCLNT_E_DEVICE_INVALIDATED;
}

// Asks an exclusive device for a sample format at a rate, in every form. The first form taken is
// `chosen`; the answer is that one's, or the last refusal's. Each try and its answer go into
// `tried` where given.
HRESULT ask_exclusive(IAudioClient* client, WasapiOutput::Sample s, uint32_t rate, uint32_t channels, uint32_t mask,
                      const WaveInfo& mix, const WaveInfo& engine, WAVEFORMATEXTENSIBLE* chosen, std::vector<std::string>* tried) {
	HRESULT hr = AUDCLNT_E_UNSUPPORTED_FORMAT;
	for (const WAVEFORMATEXTENSIBLE& f : forms_of(s, rate, channels, mask, mix, engine)) {
		hr = client->IsFormatSupported(AUDCLNT_SHAREMODE_EXCLUSIVE, &f.Format, nullptr);
		if (tried) tried->push_back(form_words(f) + ": " + answer_words(hr));
		if (hr == S_OK) {
			if (chosen) *chosen = f;
			return hr;
		}
		if (not_about_the_format(hr)) return hr;
	}
	return hr;
}

// What is remembered of the devices, by their ids, for as long as Arietta runs.
struct Remembered {
	std::mutex mutex;
	std::map<std::string, int64_t> closed_at;   // when Arietta last let go of one it had alone
	std::set<std::string> never_wakes;          // opened to be woken by it, it never did, and by the clock it plays
};
Remembered& remembered() {
	static Remembered r;
	return r;
}

// Waits a moment for a device Arietta itself has just let go of, and says whether to ask again.
bool wait_for_it(const std::string& id, int& tries) {
	std::optional<int64_t> ago;
	{
		std::lock_guard lock(remembered().mutex);
		const auto at = remembered().closed_at.find(id);
		if (at != remembered().closed_at.end()) ago = now_ms() - at->second;
	}
	const std::optional<int> ms = wait_for_own_close(tries, ago);
	if (!ms) return false;
	++tries;
	Sleep((DWORD)*ms);
	return true;
}

// Notes, when it goes, that Arietta has let go of a device. Made before what holds the device, so
// that it goes after it.
struct LetGo {
	std::string id;            // empty: nothing was held
	~LetGo() {
		if (id.empty()) return;
		std::lock_guard lock(remembered().mutex);
		remembered().closed_at[id] = now_ms();
	}
};

// Tests only: drivers that misbehave, which Wine has none of (ARIETTA_WASAPI_FAULT). "format": the
// first form of every opening is refused although the device said it takes it; "busy": in use for
// the first four tries after Arietta closed it; "silent": opened to be woken, it never wakes.
bool fault(const char* name) {
	static const char* const set = std::getenv("ARIETTA_WASAPI_FAULT");
	return set && std::strcmp(set, name) == 0;
}

// What a device takes in exclusive mode, asked format by format.
void probe_exclusive(IAudioClient* client, const WaveInfo& mix, const WaveInfo& engine, DeviceCaps& caps, HRESULT* refused, bool* only_format = nullptr) {
	using S = WasapiOutput::Sample;
	const uint32_t channels = mix.channels ? mix.channels : 2;
	const uint32_t mask = mix.mask ? mix.mask : usual_mask(channels);
	std::vector<std::string> formats;
	for (uint32_t rate : kRates) {
		bool any = false;
		for (S s : {S::S32, S::S32_24, S::S24_3, S::S16}) {
			const HRESULT hr = ask_exclusive(client, s, rate, channels, mask, mix, engine, nullptr, nullptr);
			if (only_format && hr != S_OK && hr != AUDCLNT_E_UNSUPPORTED_FORMAT) *only_format = false;
			if (hr == AUDCLNT_E_DEVICE_IN_USE || hr == AUDCLNT_E_EXCLUSIVE_MODE_NOT_ALLOWED) {
				if (refused) *refused = hr;
				return;
			}
			if (hr != S_OK) continue;
			any = true;
			caps.max_bits = std::max(caps.max_bits, valid_bits(s));
			WaveInfo i;
			i.bits = container_bits(s);
			i.valid = valid_bits(s);
			const std::string name = format_name(i);
			if (std::find(formats.begin(), formats.end(), name) == formats.end()) formats.push_back(name);
		}
		if (any) caps.rates.push_back(rate);
	}
	caps.formats = formats;
	if (!caps.rates.empty()) {
		caps.channels = channels;
		caps.layouts.push_back({channels, layout_of_mask(mask, channels)});
	}
}

// What a device can do in the way asked.
void describe(IMMDevice* device, const Endpoint& e, bool exclusive, DeviceCaps& caps) {
	caps.id = e.id;
	caps.name = e.name;
	caps.hardware = e.hardware();
	Com<IAudioClient> client;
	if (FAILED(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, client.raw()))) return;
	WAVEFORMATEX* raw = nullptr;
	if (FAILED(client->GetMixFormat(&raw))) return;
	const WaveInfo mix = info_of(raw);
	CoTaskMemFree(raw);
	if (exclusive) {
		HRESULT refused = S_OK;
		bool only_format = true;
		// Just let go of by Arietta itself (another setting of the output, another session): asked again.
		for (int tries = 0;;) {
			refused = S_OK;
			only_format = true;
			probe_exclusive(client.p, mix, engine_format(device), caps, &refused, &only_format);
			if (refused != AUDCLNT_E_DEVICE_IN_USE || !wait_for_it(e.id, tries)) break;
			caps.rates.clear();
			caps.max_bits = 0;
		}
		if (refused == AUDCLNT_E_DEVICE_IN_USE) caps.name += " (another program has it to itself)";
		else if (refused == AUDCLNT_E_EXCLUSIVE_MODE_NOT_ALLOWED) caps.name += " (Windows does not let programs have it to themselves)";
		else if (caps.rates.empty() && only_format) caps.refused_all = true;
		return;
	}
	// Shared: the engine runs at one rate and mixes in float, which carries 24 bits exactly.
	caps.rates = {mix.rate};
	caps.max_bits = 24;
	caps.formats = {"F32_LE"};
	caps.channels = mix.channels;
	caps.layouts.push_back({mix.channels, layout_of_mask(mix.mask, mix.channels)});
}

// The names of the other programs that play into the device now (shared mode).
std::vector<std::string> others_on(IAudioSessionManager2* sessions) {
	std::vector<std::string> out;
	if (!sessions) return out;
	Com<IAudioSessionEnumerator> list;
	if (FAILED(sessions->GetSessionEnumerator(list.out()))) return out;
	int count = 0;
	list->GetCount(&count);
	const DWORD self = GetCurrentProcessId();
	for (int i = 0; i < count; ++i) {
		Com<IAudioSessionControl> control;
		if (FAILED(list->GetSession(i, control.out()))) continue;
		AudioSessionState state = AudioSessionStateInactive;
		if (FAILED(control->GetState(&state)) || state != AudioSessionStateActive) continue;
		Com<IAudioSessionControl2> control2;
		if (FAILED(control->QueryInterface(__uuidof(IAudioSessionControl2), control2.raw()))) continue;
		DWORD pid = 0;
		control2->GetProcessId(&pid);
		if (pid == self) continue;
		std::string name;
		if (control2->IsSystemSoundsSession() == S_OK) {
			name = "Windows' own sounds";
		} else if (HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)) {
			wchar_t path[MAX_PATH];
			DWORD size = MAX_PATH;
			if (QueryFullProcessImageNameW(process, 0, path, &size)) {
				name = utf8(path);
				const size_t slash = name.find_last_of("\\/");
				if (slash != std::string::npos) name.erase(0, slash + 1);
				if (name.size() > 4 && (name.ends_with(".exe") || name.ends_with(".EXE"))) name.resize(name.size() - 4);
			}
			CloseHandle(process);
		}
		if (name.empty()) name = "another program";
		if (std::find(out.begin(), out.end(), name) == out.end()) out.push_back(name);
	}
	return out;
}

}  // namespace

struct OpenRequest {
	std::promise<std::string> result;      // empty: open
};

WasapiOutput::WasapiOutput(std::string id, bool exclusive) : id_(std::move(id)), exclusive_(exclusive) {}

WasapiOutput::~WasapiOutput() { close(); }

// Told by Windows when its default output changes. An output opened as "the default" follows
// it: Windows moves a stream to the new default by itself only for programs that open "the
// default" through another call (ActivateAudioInterfaceAsync); a stream on the device that was
// the default stays there (headphones plugged in, and the music went on in the loudspeakers).
// Windows calls this on a thread of its own and wants it quick: it notes the new device and
// wakes the device thread, which does the rest. Kept alive by COM's count for as long as
// Windows holds it.
class DefaultWatch final : public IMMNotificationClient {
public:
	DefaultWatch(HANDLE wake, std::string now) : now_(std::move(now)) {
		DuplicateHandle(GetCurrentProcess(), wake, GetCurrentProcess(), &wake_, 0, FALSE, DUPLICATE_SAME_ACCESS);
	}
	// The device that is the default now, if it is not the one the stream plays on; empty otherwise.
	std::string moved_to() const {
		// Checked on every render wake. Never wait for a notification that is
		// still being published. The callback wakes us after releasing the lock.
		if (!changed_.load(std::memory_order_acquire)) return {};
		std::unique_lock lock(mutex_, std::try_to_lock);
		if (!lock) return {};
		return moved_;
	}

	ULONG STDMETHODCALLTYPE AddRef() override { return (ULONG)++count_; }
	ULONG STDMETHODCALLTYPE Release() override {
		const long left = --count_;
		if (left == 0) delete this;
		return (ULONG)left;
	}
	HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** out) override {
		if (!out) return E_POINTER;
		if (iid == __uuidof(IUnknown) || iid == __uuidof(IMMNotificationClient)) {
			*out = static_cast<IMMNotificationClient*>(this);
			AddRef();
			return S_OK;
		}
		*out = nullptr;
		return E_NOINTERFACE;
	}
	HRESULT STDMETHODCALLTYPE OnDefaultDeviceChanged(EDataFlow flow, ERole role, LPCWSTR id) override {
		// The default for music (Windows sets "console" and "multimedia" together; the one for
		// calls is another matter). None at all: the device is gone too, which the stream notices.
		if (flow != eRender || role != eConsole || !id) return S_OK;
		const std::string next = utf8(id);
		{
			std::lock_guard lock(mutex_);
			if (next == now_) {
				changed_.store(false, std::memory_order_release);
				moved_.clear();          // back to where it plays before it was acted on
				return S_OK;
			}
			moved_ = next;
			changed_.store(true, std::memory_order_release);
		}
		if (wake_) SetEvent(wake_);
		return S_OK;
	}
	HRESULT STDMETHODCALLTYPE OnDeviceAdded(LPCWSTR) override { return S_OK; }
	HRESULT STDMETHODCALLTYPE OnDeviceRemoved(LPCWSTR) override { return S_OK; }
	HRESULT STDMETHODCALLTYPE OnDeviceStateChanged(LPCWSTR, DWORD) override { return S_OK; }
	HRESULT STDMETHODCALLTYPE OnPropertyValueChanged(LPCWSTR, const PROPERTYKEY) override { return S_OK; }

private:
	~DefaultWatch() {
		if (wake_) CloseHandle(wake_);
	}
	std::atomic<long> count_{1};
	HANDLE wake_ = nullptr;
	mutable std::mutex mutex_;
	std::atomic<bool> changed_{false};
	const std::string now_;
	std::string moved_;
};

std::string WasapiOutput::last_error() const {
	std::lock_guard lock(text_mutex_);
	return error_;
}

void WasapiOutput::fail(const std::string& text, bool retry) {
	{
		std::lock_guard lock(text_mutex_);
		if (error_.empty()) error_ = text;
	}
	retry_ = retry;
	failed_ = true;
}

std::string WasapiOutput::moved() const {
	std::lock_guard lock(text_mutex_);
	return moved_;
}

bool WasapiOutput::open(const AudioFormat& fmt, std::string* error) {
	close();
	form_refused_ = false;
	fmt_ = fmt;
	const auto refuse = [&](const std::string& why) {
		if (error) *error = why;
		return false;
	};
	if (fmt.kind == SampleKind::Coded) return refuse("streams for a receiver to decode do not go through this output yet");
	if (fmt.channels == 0 || fmt.channels > kMaxChannels) return refuse("the audio has " + std::to_string(fmt.channels) + " channels");
	transport_ = Transport::Pcm;
	if (fmt.kind == SampleKind::DSD) {
		if (!allow_dop_ && !dop_only_) return refuse("Windows has no native DSD, and DSD over PCM is not switched on for this output");
		if (!exclusive_) return refuse("DSD over PCM needs the device to itself (the exclusive way): through Windows' audio engine it cannot be kept intact");
		if (fmt.rate % 16 != 0) return refuse("this DSD rate cannot be sent as DSD over PCM");
		transport_ = Transport::Dop;
	}
	quit_ = failed_ = retry_ = paused_ = discard_req_ = false;
	started_ = draining_ = false;
	drained_to_ = UINT64_MAX;
	wpos_ = rpos_ = 0;
	delay_frames_ = 0;
	starved_bytes_ = 0;
	dop_frames_ = 0;
	last_fed_ms_ = now_ms();
	carry_.clear();
	{
		std::lock_guard lock(text_mutex_);
		error_.clear();
		moved_.clear();
		facts_ = PathFacts{};
	}
	wake_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
	auto request = std::make_shared<OpenRequest>();
	std::future<std::string> answer = request->result.get_future();
	thread_ = std::thread([this, request] { run(request); });
	const std::string problem = answer.get();
	// What it lists and does not take after all is planned for otherwise the next time.
	if (!problem.empty() && form_refused_ && have_caps_) caps_.refusals.push_back({least_bits(fmt_, allow_float_to_16()), fmt_.channels, fmt_.rate});
	if (!problem.empty()) {
		thread_.join();
		CloseHandle((HANDLE)wake_);
		wake_ = nullptr;
		return refuse(problem);
	}
	return true;
}

void WasapiOutput::close() {
	if (!thread_.joinable()) return;
	// Stopped in mid-music: what plays fades out first (the device thread does it as part of discarding).
	if (transport_ == Transport::Pcm && started_.load() && !paused_.load() && !failed_.load() && rpos_.load() < wpos_.load()) discard();
	quit_ = true;
	SetEvent((HANDLE)wake_);
	thread_.join();
	CloseHandle((HANDLE)wake_);
	wake_ = nullptr;
}

void WasapiOutput::run(std::shared_ptr<OpenRequest> request) {
	ComScope com;
	// The Multimedia Class Scheduler: the priority Windows gives sound.
	DWORD task_index = 0;
	HANDLE task = AvSetMmThreadCharacteristicsW(L"Pro Audio", &task_index);
	if (!task) SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
	const bool debug = std::getenv("ARIETTA_WASAPI_DEBUG") != nullptr;

	LetGo let_go;
	Com<IMMDeviceEnumerator> enumerator;
	Com<IMMDevice> device;
	Com<IAudioClient> client;
	Com<IAudioRenderClient> render;
	Com<IAudioClock> clock;
	Com<ISimpleAudioVolume> session_volume;
	Com<IAudioEndpointVolume> endpoint_volume;
	Com<IAudioSessionManager2> sessions;
	HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
	UINT32 buffer_frames = 0;
	bool timed = false;            // exclusive by the clock, not woken by the device
	DWORD tick_ms = 5;
	UINT64 clock_rate = 1;
	DWORD hardware_volume = 0;
	Endpoint endpoint;
	WaveInfo mix, engine;
	WAVEFORMATEXTENSIBLE wfx{};
	REFERENCE_TIME usual_period = 0;

	// Exclusive: the device in the form `wfx`, on a client of its own (one that was refused is no
	// use any more), woken by the device for each buffer of one period, or by the clock with five
	// periods of room, the way other players' "push" mode goes.
	const auto initialize = [&](bool by_clock) -> HRESULT {
		const DWORD how = AUDCLNT_STREAMFLAGS_NOPERSIST | (by_clock ? 0u : (DWORD)AUDCLNT_STREAMFLAGS_EVENTCALLBACK);
		const int periods = by_clock ? 5 : 1;
		REFERENCE_TIME period = std::max<REFERENCE_TIME>(usual_period, 100000);   // at least 10 ms a buffer
		HRESULT hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, client.raw());
		if (FAILED(hr)) return hr;
		hr = client->Initialize(AUDCLNT_SHAREMODE_EXCLUSIVE, how, period * periods, period, &wfx.Format, nullptr);
		if (hr == AUDCLNT_E_BUFFER_SIZE_NOT_ALIGNED) {
			// The device wants its own size of buffer: that, in time, and a new client.
			UINT32 frames = 0;
			if (FAILED(client->GetBufferSize(&frames)) || frames == 0) return hr;
			period = (REFERENCE_TIME)(10000000.0 * frames / periods / wfx.Format.nSamplesPerSec + 0.5);
			if (const HRESULT again = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, client.raw()); FAILED(again)) return again;
			hr = client->Initialize(AUDCLNT_SHAREMODE_EXCLUSIVE, how, period * periods, period, &wfx.Format, nullptr);
		}
		if (SUCCEEDED(hr)) {
			let_go.id = endpoint.id;
			tick_ms = (DWORD)std::clamp<REFERENCE_TIME>(period / 20000, 1, 20);   // half a period
		}
		return hr;
	};
	// What is had of an opened client: its size of buffer, the way in, its clock.
	const auto take_up = [&]() -> std::string {
		HRESULT hr = S_OK;
		render.reset();
		clock.reset();
		if (!timed && !fault("silent") && FAILED(hr = client->SetEventHandle(event))) return "the device cannot wake Arietta (" + hr_words(hr) + ")";
		if (FAILED(hr = client->GetBufferSize(&buffer_frames)) || buffer_frames == 0) return "the device reports no buffer";
		if (FAILED(hr = client->GetService(__uuidof(IAudioRenderClient), render.raw()))) return "the device takes no audio (" + hr_words(hr) + ")";
		if (FAILED(client->GetService(__uuidof(IAudioClock), clock.raw())) || FAILED(clock->GetFrequency(&clock_rate)) || clock_rate == 0) clock.reset();
		return {};
	};

	const auto setup = [&]() -> std::string {
		if (!com.ok()) return "Windows' COM could not be started for the sound";
		HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator), enumerator.raw());
		if (FAILED(hr)) return "Windows' list of sound devices cannot be read (" + hr_words(hr) + ")";
		hr = id_.empty() ? enumerator->GetDefaultAudioEndpoint(eRender, eConsole, device.out()) : enumerator->GetDevice(wide(id_).c_str(), device.out());
		if (FAILED(hr)) return id_.empty() ? "Windows has no sound output to play to" : "this output is not there (unplugged, switched off or disabled?)";
		DWORD state = 0;
		if (FAILED(device->GetState(&state)) || state != DEVICE_STATE_ACTIVE) return "this output is not available now (unplugged, switched off or disabled?)";
		endpoint = read_endpoint(device.p);
		engine = engine_format(device.p);
		if (FAILED(hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, client.raw()))) return "the device cannot be opened (" + hr_words(hr) + ")";
		WAVEFORMATEX* raw = nullptr;
		if (FAILED(hr = client->GetMixFormat(&raw))) return "the device cannot be asked for its format (" + hr_words(hr) + ")";
		mix = info_of(raw);
		CoTaskMemFree(raw);

		// The format: one that carries the stream exactly (exclusive), or float for the engine.
		const uint32_t channels = fmt_.channels;
		const uint32_t rate = transport_ == Transport::Dop ? fmt_.rate / 16 : fmt_.rate;
		using S = Sample;
		std::vector<S> candidates;
		if (transport_ == Transport::Dop) candidates = {S::S32_24, S::S24_3, S::S32};
		else if (!exclusive_) candidates = {S::F32};
		else if (fmt_.pcm == PcmFormat::S16 || (floating_pcm(fmt_.pcm) && allow_float_to_16())) candidates = {S::S32, S::S32_24, S::S24_3, S::S16};   // room for the volume stage, as in the other outputs
		else if (fmt_.pcm == PcmFormat::S32 && fmt_.bits > 24) candidates = {S::S32};
		else candidates = {S::S32, S::S32_24, S::S24_3};
		const uint32_t mask = mask_for(fmt_);
		DWORD flags = AUDCLNT_STREAMFLAGS_EVENTCALLBACK;      // (Windows keeps the level set for Arietta in its mixer)
		REFERENCE_TIME minimum = 0;
		client->GetDevicePeriod(&usual_period, &minimum);
		if (exclusive_) {
			// Each form that carries the stream exactly, in order: asked about, then opened. A driver
			// may say that it takes one and then refuse it; the next may do.
			struct Form {
				S sample;
				WAVEFORMATEXTENSIBLE wave;
			};
			std::vector<Form> forms;
			for (S s : candidates)
				for (const WAVEFORMATEXTENSIBLE& f : forms_of(s, rate, channels, mask, mix, engine)) forms.push_back({s, f});
			bool by_clock = false;
			{
				std::lock_guard lock(remembered().mutex);
				by_clock = remembered().never_wakes.contains(endpoint.id);
			}
			HRESULT refused = S_OK;      // the last answer to an opening of a form the device had said it takes
			int tries = 0, busy_faults = 0;
			bool closed_before = false;
			{
				std::lock_guard lock(remembered().mutex);
				closed_before = remembered().closed_at.contains(endpoint.id);
			}
			const auto attempt = [&](size_t i, bool clocked) {
				wfx = forms[i].wave;
				Com<IAudioClient> asked;
				if (FAILED(hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, asked.raw()))) return OpenAnswer::Other;
				hr = asked->IsFormatSupported(AUDCLNT_SHAREMODE_EXCLUSIVE, &wfx.Format, nullptr);
				asked.reset();
				if (fault("busy") && closed_before && busy_faults++ < 4) hr = AUDCLNT_E_DEVICE_IN_USE;
				if (debug) std::fprintf(stderr, "[wasapi] %u Hz, %u channels: %s: %s\n", rate, channels, form_words(forms[i].wave).c_str(), answer_words(hr).c_str());
				if (hr != S_OK) return hr == AUDCLNT_E_DEVICE_IN_USE ? OpenAnswer::Busy : not_about_the_format(hr) ? OpenAnswer::Other : OpenAnswer::Format;
				hr = fault("format") && i == 0 ? AUDCLNT_E_UNSUPPORTED_FORMAT : initialize(clocked || fault("silent"));
				if (debug) std::fprintf(stderr, "[wasapi] opened %s: %s\n", clocked ? "by the clock" : "to be woken by the device", answer_words(hr).c_str());
				if (SUCCEEDED(hr)) return OpenAnswer::Taken;
				client.reset();
				if (hr == AUDCLNT_E_DEVICE_IN_USE) return OpenAnswer::Busy;
				if (hr != AUDCLNT_E_UNSUPPORTED_FORMAT && hr != E_INVALIDARG) return OpenAnswer::Other;
				refused = hr;
				return OpenAnswer::Format;
			};
			client.reset();
			const ExclusiveOpening opening = open_exclusively(forms.size(), by_clock, attempt, [&] {
				if (!wait_for_it(endpoint.id, tries)) return false;
				if (debug) std::fprintf(stderr, "[wasapi] in use just after Arietta closed it: asked again\n");
				return true;
			});
			if (opening.answer == OpenAnswer::Busy) return hr_words(AUDCLNT_E_DEVICE_IN_USE);
			if (opening.answer == OpenAnswer::Other) return not_about_the_format(hr) ? hr_words(hr) : "the device would not open (" + hr_words(hr) + ")";
			if (opening.answer == OpenAnswer::Format) {
				form_refused_ = transport_ == Transport::Pcm;
				if (refused != S_OK) return "the device would not open (" + hr_words(refused) + ")";
				if (transport_ == Transport::Dop) return "the device does not take the carrier of DSD over PCM (" + khz(rate) + ", 24 bits)";
				return "the device does not take " + khz(rate) + " with " + std::to_string(channels) + " channels and " +
				       std::to_string(fmt_.pcm == PcmFormat::S16 ? 16u : fmt_.bits) + " bits or more";
			}
			timed = opening.timed;
			sample_ = forms[opening.form].sample;
			mask_taken_ = wfx.Format.wFormatTag == WAVE_FORMAT_EXTENSIBLE ? wfx.dwChannelMask : usual_mask(channels);
		} else {
			sample_ = S::F32;
			wfx = wave_format(S::F32, rate, channels, mask);
			WAVEFORMATEX* closest = nullptr;
			hr = client->IsFormatSupported(AUDCLNT_SHAREMODE_SHARED, &wfx.Format, &closest);
			if (closest) CoTaskMemFree(closest);
			// Another rate or other channels than the engine's: Windows converts (and the path says so,
			// so that the player can do the rate itself).
			if (hr != S_OK) flags |= AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
		}

		if (!exclusive_) {
			hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, 500000, 0, &wfx.Format, nullptr);   // 50 ms of room
			if (FAILED(hr)) return "the device would not open (" + hr_words(hr) + ")";
		}
		if (const std::string problem = take_up(); !problem.empty()) return problem;
		if (!exclusive_) {
			client->GetService(__uuidof(ISimpleAudioVolume), session_volume.raw());
			device->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr, sessions.raw());
		}
		if (SUCCEEDED(device->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr, endpoint_volume.raw()))) endpoint_volume->QueryHardwareSupport(&hardware_volume);
		if (debug) std::fprintf(stderr, "[wasapi] %s: %s, %s at %u Hz, buffer of %u frames\n", endpoint.name.c_str(),
		                        !exclusive_ ? "shared" : timed ? "exclusive, by the clock" : "exclusive, woken by the device",
		                        format_name(info_of(&wfx.Format)).c_str(), rate, buffer_frames);

		// What the rest of the output works with.
		rate_ = rate;
		sample_bytes_ = container_bits(sample_) / 8;
		stride_ = sample_bytes_ * channels;
		in_group_ = transport_ == Transport::Dop ? 2 * (size_t)channels : fmt_.frame_bytes();
		if (transport_ == Transport::Dop) dop_packer_ = DopPacker(channels);
		if (transport_ == Transport::Pcm) {
			const VolumeKernel::Container container = sample_ == S::S16 ? VolumeKernel::Container::S16
			                                        : sample_ == S::S24_3 ? VolumeKernel::Container::S24_3
			                                        : sample_ == S::F32 ? VolumeKernel::Container::F32 : VolumeKernel::Container::S32;
			if (sample_ == S::F32) {
				// Windows' engine mixes in float, which carries 24 bits exactly; the device has its own.
				volume_.configure(channels, rate, container, fmt_.bits);
				volume_.set_carry_bits(24);       // the engine mixes in float
				volume_.set_device_bits(engine.ok && !engine.is_float && engine.valid ? engine.valid : 0u);
			} else {
				const unsigned bits = valid_bits(sample_);
				volume_.configure(channels, rate, container, floating_pcm(fmt_.pcm) ? 32u : std::min<unsigned>(fmt_.bits, bits));
				volume_.set_carry_bits(32);
				volume_.set_device_bits(conversion_bits(fmt_.pcm, bits));
			}
		}
		volume_.set_gain(transport_ == Transport::Pcm ? gain_.load() : 1.0);
		volume_.settle();
		const double lead = lead_in_ >= 0 ? lead_in_ : endpoint.form_factor == kDigitalDisplay ? kLeadInDisplay : 0.0;
		lead_frames_ = (size_t)std::llround(std::min(lead, 10.0) * rate);
		hold_signal_ = endpoint.form_factor == kDigitalDisplay || lead_frames_ > 0;
		const size_t per_second = (size_t)rate * stride_;
		ring_.configure(stride_, fmt_, transport_ == Transport::Pcm && sample_ != S::F32, per_second * 5 / 2 / stride_);
		fill_limit_ = per_second * 2 / stride_ * stride_;
		return {};
	};
	const std::string problem = setup();
	if (!problem.empty()) {
		request->result.set_value(problem);
		CloseHandle(event);
		if (task) AvRevertMmThreadCharacteristics(task);
		return;
	}
	// Opened as "the default": told when Windows' default output becomes another one.
	struct Watching {
		IMMDeviceEnumerator* enumerator = nullptr;
		DefaultWatch* watch = nullptr;
		~Watching() {
			if (!watch) return;
			enumerator->UnregisterEndpointNotificationCallback(watch);
			watch->Release();
		}
	} watching;
	if (id_.empty()) {
		watching.watch = new DefaultWatch((HANDLE)wake_, endpoint.id);
		if (SUCCEEDED(enumerator->RegisterEndpointNotificationCallback(watching.watch))) {
			watching.enumerator = enumerator.p;
		} else {
			watching.watch->Release();
			watching.watch = nullptr;
		}
	}

	// Facts for the path line: what is known from the start, then what changes (volumes, other programs).
	const auto refresh_facts = [&] {
		PathFacts f;
		f.stream = fmt_;
		f.transport = transport_ == Transport::Dop ? PathFacts::Transport::Dop : PathFacts::Transport::Pcm;
		if (transport_ == Transport::Dop) {
			f.stream = AudioFormat{};
			f.stream.kind = SampleKind::PCM;
			f.stream.rate = rate_;
			f.stream.channels = fmt_.channels;
			f.stream.pcm = PcmFormat::S32;
			f.stream.bits = 24;
		}
		f.have_target = true;
		f.target = endpoint.name;
		f.hardware = endpoint.hardware();
		f.bluetooth = endpoint.bluetooth();
		f.have_device_format = true;
		f.have_stream_volume = true;
		f.have_device_volume = true;
		if (exclusive_) {
			// Nothing of Windows' between: the device runs at the stream's rate in the format chosen;
			// the device's volume, if any, is its own hardware's.
			WaveInfo i;
			i.bits = container_bits(sample_);
			i.valid = valid_bits(sample_);
			f.graph_rate = rate_;
			f.device_format = format_name(i);
			f.device_rate = rate_;
			f.device_channels = fmt_.channels;
			// As the device took it: a format without a mask names no loudspeakers, and the device
			// then takes the channels one by one.
			f.device_layout = mask_taken_ ? layout_of_mask(mask_taken_, fmt_.channels) : ChannelLayout{};
			f.no_mixer = true;
			f.device_bits = valid_bits(sample_);
		} else {
			f.graph_rate = mix.rate;
			f.device_format = engine.ok ? format_name(engine) : "F32_LE";
			f.device_rate = engine.ok ? engine.rate : mix.rate;
			f.device_channels = mix.channels;
			f.device_layout = layout_of_mask(mix.mask, mix.channels);
			f.device_bits = engine.ok && !engine.is_float ? engine.valid : 24;
			if (session_volume) {
				float level = 1.0f;
				BOOL muted = FALSE;
				if (SUCCEEDED(session_volume->GetMasterVolume(&level))) f.stream_volume_min = f.stream_volume_max = level;
				// (Its channels apart are another thing, which a program may set for the session.)
				if (SUCCEEDED(session_volume->GetMute(&muted))) f.stream_muted = muted;
			} else {
				f.have_stream_volume = false;
			}
			if (endpoint_volume) {
				// Done by the device's own hardware, it leaves the samples alone; otherwise the engine does it.
				float db = 0.0f;
				BOOL muted = FALSE;
				if (!(hardware_volume & ENDPOINT_HARDWARE_SUPPORT_VOLUME)) {
					// Of each channel: a balance to one side leaves the level of the whole as it is.
					std::vector<double> levels;
					UINT count = 0;
					if (SUCCEEDED(endpoint_volume->GetChannelCount(&count)))
						for (UINT c = 0; c < count && c < 64 && SUCCEEDED(endpoint_volume->GetChannelVolumeLevel(c, &db)); ++c) levels.push_back(db);
					if (levels.size() != count) levels.clear();
					if (levels.empty() && SUCCEEDED(endpoint_volume->GetMasterVolumeLevel(&db))) levels.push_back(db);
					volume_of_channels(levels, f);
				}
				if (!(hardware_volume & ENDPOINT_HARDWARE_SUPPORT_MUTE) && SUCCEEDED(endpoint_volume->GetMute(&muted))) f.device_muted = muted;
			} else {
				f.have_device_volume = false;
			}
			f.others = others_on(sessions.p);
			f.unchecked = windows_engine_unchecked(endpoint.effects_off == 1, endpoint.name);
		}
		std::lock_guard lock(text_mutex_);
		facts_ = std::move(f);
	};
	refresh_facts();
	if (transport_ == Transport::Dop) {
		// DoP words leave only over a path that passes them on untouched, as on every output.
		PathFacts f;
		{
			std::lock_guard lock(text_mutex_);
			f = facts_;
		}
		const std::string blocker = dop_blocker(f, dop_trust_virtual_);
		if (!blocker.empty()) {
			request->result.set_value("DSD over PCM is not possible: " + blocker);
			CloseHandle(event);
			if (task) AvRevertMmThreadCharacteristics(task);
			return;
		}
	}

	// Silence in the whole buffer, then the device starts. It runs from now until the stream is
	// closed, with silence where there is no audio (a pause stops it after a while).
	uint64_t dev_written = 0;      // device frames written since the clock last began at zero
	uint64_t idle_run = 0;         // frames of silence written since the last frame of audio
	const auto prefill = [&]() -> bool {
		BYTE* data = nullptr;
		if (FAILED(render->GetBuffer(buffer_frames, &data))) return false;
		fill_idle(data, buffer_frames);
		if (transport_ == Transport::Dop) stamp_markers(data, buffer_frames);
		if (FAILED(render->ReleaseBuffer(buffer_frames, 0))) return false;
		dev_written = idle_run = buffer_frames;
		return true;
	};
	if (!prefill() || FAILED(client->Start())) {
		request->result.set_value("the device would not start");
		CloseHandle(event);
		if (task) AvRevertMmThreadCharacteristics(task);
		return;
	}
	request->result.set_value({});

	const size_t head_start = std::min<size_t>(fill_limit_, (size_t)(rate_ * 0.15) * stride_);
	const size_t fade_frames = (size_t)(rate_ * 0.015) + 2;
	size_t lead_left = lead_frames_;
	bool primed = false;
	enum class Cut { None, Pause, Discard } cut = Cut::None;
	size_t peeked = 0;             // frames of audio beyond the read position used for the fade of a cut
	bool held = false;             // paused: silence goes out
	bool held_faded = false;       // ... and it began with a fade, so the end of the pause fades in
	bool stopped = false;          // paused long enough that the device was stopped
	bool moving = false;           // Windows' default output is another one now: what plays fades, then the stream ends
	std::string moved_words;
	int64_t held_since = 0;
	int64_t facts_at = now_ms();
	const int64_t hold_ms = transport_ == Transport::Dop || hold_signal_ ? 600'000 : 500;

	const auto measure = [&] {
		int64_t delay = 0;
		UINT64 position = 0, qpc = 0;
		if (clock && SUCCEEDED(clock->GetPosition(&position, &qpc))) {
			const auto played = (int64_t)((double)position * rate_ / (double)clock_rate);
			delay = std::max<int64_t>(0, (int64_t)dev_written - played);
		} else {
			UINT32 padding = 0;
			if (SUCCEEDED(client->GetCurrentPadding(&padding))) delay = padding;
		}
		// Silence of ours at the end of what the device holds is not audio still to be heard.
		delay_frames_.store(std::max<int64_t>(0, delay - (int64_t)idle_run));
		return delay;
	};
	const auto finish_discard = [&] {
		const int64_t delay = measure();
		rpos_.store(discard_to_.load());   // where the ring stood when the jump was asked for (discard waits half a second)
		delay_frames_ = 0;
		idle_run = (uint64_t)std::max<int64_t>(delay, 0);   // what the device still holds is not audio of the new place
		primed = false;
		cut = Cut::None;
		held_faded = false;                                   // how the new place begins is the player's to say
		if (debug) std::fprintf(stderr, "[wasapi] jump: the device runs on with silence\n");
		discard_req_ = false;
	};
	// Whether audio is going out now, so that a cut has something to fade.
	const auto audible = [&] { return transport_ == Transport::Pcm && primed && !held && lead_left == 0 && rpos_.load() < wpos_.load(); };

	// Fills `n` frames of the device's buffer.
	uint64_t taken = 0;            // bytes of the ring the last produce() moved past (a jump in it: since that)
	const auto produce = [&](uint8_t* out, size_t n) {
		size_t done = 0;
		taken = 0;
		while (done < n) {
			uint8_t* at = out + done * stride_;
			const size_t want = n - done;
			// Requests: a jump, a pause, the end of a pause.
			if (discard_req_.load() && cut != Cut::Discard) {
				if (audible() || cut == Cut::Pause) {
					if (cut == Cut::None) {
						volume_.fade_out();
						peeked = 0;
					}
					cut = Cut::Discard;
				} else {
					finish_discard();
					taken = 0;
				}
			}
			if ((paused_.load() || moving) && !held && cut == Cut::None) {
				if (audible()) {
					volume_.fade_out();
					peeked = 0;
					cut = Cut::Pause;
				} else {
					held = true;
					held_faded = false;
					held_since = now_ms();
				}
			}
			if (!paused_.load() && !moving && held) {
				held = false;
				if (held_faded) volume_.fade_in();
				held_faded = false;
			}
			size_t k = 0;
			bool audio = false;
			if (cut != Cut::None) {
				// The fade of a cut: the audio that would come next, fading out, without taking it.
				const uint64_t r = rpos_.load(std::memory_order_relaxed) + peeked * stride_, w = wpos_.load(std::memory_order_acquire);
				k = std::min<size_t>(want, r < w ? (size_t)((w - r) / stride_) : 0);
				k = std::min(k, fade_frames + 2 > peeked ? fade_frames + 2 - peeked : 0);
				if (k > 0 && !volume_.silent()) {
					ring_.read(r, at, k, &volume_);
					peeked += k;
					audio = true;      // heard, though it comes again: no silence of ours
				} else {
					// Faded to silence (or nothing more to fade): the cut is done.
					if (cut == Cut::Discard) {
						finish_discard();
						taken = 0;
					} else {
						held = true;
						held_faded = true;
						held_since = now_ms();
						cut = Cut::None;
					}
					continue;
				}
			} else if (!held && lead_left > 0) {
				k = std::min(want, lead_left);
				fill_idle(at, k);
				lead_left -= k;
			} else if (!held) {
				const uint64_t r = rpos_.load(std::memory_order_relaxed), w = wpos_.load(std::memory_order_acquire);
				if (!primed && ((size_t)(w - r) >= head_start || draining_.load())) primed = true;
				const size_t have = primed ? (size_t)((w - r) / stride_) : 0;
				k = std::min(want, have);
				if (k > 0) {
					ring_.read(r, at, k, transport_ == Transport::Pcm ? &volume_ : nullptr);
					rpos_.store(r + k * stride_, std::memory_order_release);
					taken += k * stride_;
					audio = true;
				} else {
					k = want;
					fill_idle(at, k);
					// No audio although the stream is in full flow: the computer was too busy.
					if (primed && started_.load() && !draining_.load()) starved_bytes_.fetch_add(k * stride_);
				}
			} else {
				k = want;
				fill_idle(at, k);
			}
			if (audio) idle_run = 0;
			else idle_run += k;
			done += k;
		}
		if (transport_ == Transport::Dop) stamp_markers(out, n);
		dev_written += n;
	};

	// Shared, a device that was taken away and given back, or whose format was changed in Windows'
	// settings, plays on when opened again (the player does that at the place heard).
	const auto worth_reopening = [&](HRESULT hr) {
		return !exclusive_ && (hr == AUDCLNT_E_DEVICE_INVALIDATED || hr == AUDCLNT_E_RESOURCES_INVALIDATED);
	};
	const HANDLE waits[2] = {event, (HANDLE)wake_};
	bool woken = false;            // the device has asked for a buffer since the stream was opened
	bool instead = false;          // it never did, and was opened again by the clock
	// Opened to be woken by the device, which then never asks for a buffer (seen with some HDMI,
	// Bluetooth and USB drivers): the same device in the same format again, by the clock. Nothing of
	// the music has been taken yet, so nothing is lost. Once for a stream.
	const auto by_the_clock_instead = [&] {
		client->Stop();
		render.reset();
		clock.reset();
		client.reset();
		{
			std::lock_guard lock(remembered().mutex);
			remembered().closed_at[endpoint.id] = now_ms();
		}
		HRESULT hr = S_OK;
		for (int tries = 0;;) {
			hr = initialize(true);
			if (hr != AUDCLNT_E_DEVICE_IN_USE || !wait_for_it(endpoint.id, tries)) break;
		}
		if (FAILED(hr)) {
			client.reset();
			return false;
		}
		timed = instead = true;
		if (!take_up().empty() || !prefill() || FAILED(client->Start())) return false;
		if (debug) std::fprintf(stderr, "[wasapi] the device never asked for a buffer: opened again by the clock, buffer of %u frames\n", buffer_frames);
		return true;
	};
	StallWatch takes;              // whether it goes on taking buffers; that it calls says nothing of that
	uint64_t buffers = 0;          // ... which it has taken
	while (!quit_.load()) {
		const DWORD woke = WaitForMultipleObjects(2, waits, FALSE, stopped ? 50 : timed ? tick_ms : exclusive_ && !woken ? 1000 : 2000);
		if (woke == WAIT_OBJECT_0) woken = true;
		if (quit_.load()) break;
		if (watching.watch && !moving) {
			const std::string to = watching.watch->moved_to();
			if (!to.empty()) {
				// What plays fades out here (as at a pause, the read position stays, so the player
				// goes on from what was heard), then the stream ends and is opened on the new default.
				Com<IMMDevice> next;
				std::string name;
				if (SUCCEEDED(enumerator->GetDevice(wide(to).c_str(), next.out()))) name = read_endpoint(next.p).name;
				moved_words = "Windows' default output is now " + (name.empty() ? std::string("another one") : name) + "; the music goes on there";
				moving = true;
				if (debug) std::fprintf(stderr, "[wasapi] the default output is now %s\n", name.c_str());
			}
		}
		const auto move_now = [&] {
			{
				std::lock_guard lock(text_mutex_);
				moved_ = moved_words;
			}
			fail(moved_words, true);
		};
		if (moving && (stopped || (held && cut == Cut::None && measure() <= (int64_t)idle_run) || (!audible() && cut == Cut::None && !held))) {
			// Nothing audible, or the fade has been heard to its end.
			move_now();
			break;
		}
		if (stopped) {
			// Paused long enough that the device was stopped: requests are carried out without it.
			if (discard_req_.load()) finish_discard();
			if (paused_.load()) {
				if (const auto r = rpos_.load(); draining_.load() && r == wpos_.load()) drained_to_ = r;
				continue;
			}
			// The end of the pause: the device starts again from an empty buffer, behind the lead.
			if (const HRESULT reset = client->Reset(); FAILED(reset)) {
				fail("the device would not start again after the pause (" + hr_words(reset) + ")", worth_reopening(reset));
				break;
			}
			if (!prefill() || FAILED(client->Start())) {
				fail("the device would not start again after the pause");
				break;
			}
			stopped = false;
			takes.begin_again();
			lead_left = lead_frames_;
			if (debug) std::fprintf(stderr, "[wasapi] the device starts again after a long pause\n");
			continue;
		}
		if (woke == WAIT_TIMEOUT && !timed && exclusive_ && !woken) {
			// Not one call since it was opened.
			if (!by_the_clock_instead()) {
				fail("the device stopped taking audio (was it unplugged or switched off?)");
				break;
			}
			takes.begin_again();
			continue;
		}
		if (woke == WAIT_TIMEOUT && !timed) {
			// No call from the device in two seconds while it should run.
			if (!paused_.load()) {
				fail("the device stopped taking audio (was it unplugged or switched off?)");
				break;
			}
			continue;
		}
		if (timed ? woke != WAIT_TIMEOUT : woke != WAIT_OBJECT_0) continue;
		UINT32 n = buffer_frames;
		if (!exclusive_ || timed) {
			UINT32 padding = 0;
			const HRESULT hr = client->GetCurrentPadding(&padding);
			if (FAILED(hr)) {
				fail(hr_words(hr), worth_reopening(hr));
				break;
			}
			n = buffer_frames - std::min(padding, buffer_frames);
		}
		if (takes.stalled(true, buffers, now_ms(), 2000)) {
			fail("the device stopped taking audio (was it unplugged or switched off?)");
			break;
		}
		if (n > 0) {
			BYTE* data = nullptr;
			const HRESULT hr = render->GetBuffer(n, &data);
			// Not all of it free yet, or (exclusive, by events) a buffer the device cannot hand out
			// this time, as Microsoft's documentation allows: the next time, but not for ever (`takes`).
			if (hr == AUDCLNT_E_BUFFER_TOO_LARGE || (exclusive_ && hr == AUDCLNT_E_BUFFER_ERROR)) continue;
			if (FAILED(hr)) {
				// Gone, or (shared) its format was changed in Windows' settings: reopening may help there.
				fail(hr_words(hr), worth_reopening(hr));
				break;
			}
			const uint64_t written_before = dev_written, idle_before = idle_run;
			produce(data, n);
			const HRESULT released = render->ReleaseBuffer(n, 0);
			if (FAILED(released)) {
				// Nothing of it reaches the device: the place stays the last one it took.
				rpos_.fetch_sub(taken, std::memory_order_acq_rel);
				dev_written = written_before;
				idle_run = idle_before;
				fail(hr_words(released), worth_reopening(released));
				break;
			}
			++buffers;
			if (instead) {
				// It plays this way: from now on it is opened so at once.
				instead = false;
				std::lock_guard lock(remembered().mutex);
				remembered().never_wakes.insert(endpoint.id);
			}
		}
		const int64_t delay = measure();
		if (n > 0) last_fed_ms_.store(now_ms());
		// The facts for the path line, with the device's buffer just filled (asking Windows about
		// other programs can take a few milliseconds).
		if (now_ms() - facts_at >= 500) {
			refresh_facts();
			facts_at = now_ms();
		}
		// The end: everything handed over has played, and the device holds only silence of ours.
		const uint64_t handed = rpos_.load();
		if (draining_.load() && cut == Cut::None && handed == wpos_.load() && delay <= (int64_t)idle_run) {
			delay_frames_ = 0;
			drained_to_ = handed;
		}
		// A pause that has gone on long enough stops the device (Windows does not sleep while a
		// stream runs); a receiver keeps its signal for ten minutes first.
		if (held && now_ms() - held_since >= hold_ms && delay <= (int64_t)idle_run) {
			client->Stop();
			stopped = true;
			if (debug) std::fprintf(stderr, "[wasapi] the device is stopped during the pause\n");
		}
	}
	if (client) client->Stop();
	CloseHandle(event);
	if (task) AvRevertMmThreadCharacteristics(task);
}

void WasapiOutput::fill_idle(uint8_t* out, size_t frames) {
	const size_t bytes = frames * stride_;
	if (transport_ == Transport::Dop) {
		// DSD silence (0x69) in both data bytes of every word; the marker is stamped afterwards.
		for (size_t i = 0; i < bytes; i += sample_bytes_) {
			std::memset(out + i, 0, sample_bytes_);
			out[i + sample_bytes_ - 3] = 0x69;
			out[i + sample_bytes_ - 2] = 0x69;
		}
		return;
	}
	std::memset(out, 0, bytes);
}

void WasapiOutput::stamp_markers(uint8_t* out, size_t frames) {
	// The marker alternates frame by frame, whatever the words hold (audio or silence).
	for (size_t f = 0; f < frames; ++f, ++dop_frames_) {
		const uint8_t marker = (dop_frames_ & 1) ? 0xFA : 0x05;
		for (uint32_t c = 0; c < fmt_.channels; ++c) out[(f * fmt_.channels + c) * sample_bytes_ + sample_bytes_ - 1] = marker;
	}
}

void WasapiOutput::convert(const uint8_t* in, size_t bytes) {
	if (transport_ == Transport::Dop) {
		packed_.resize(bytes * 2);
		dop_packer_.pack(in, packed_.data(), bytes);   // per sample: 0, newer byte, older byte, marker
		const size_t samples = bytes / 2;
		if (sample_bytes_ == 4) {
			scratch_ = packed_;
		} else {
			scratch_.resize(samples * 3);
			for (size_t i = 0; i < samples; ++i) std::memcpy(scratch_.data() + i * 3, packed_.data() + i * 4 + 1, 3);
		}
		return;
	}
	const size_t samples = bytes / fmt_.frame_bytes() * fmt_.channels;
	scratch_.resize(samples * sample_bytes_);
	uint8_t* out = scratch_.data();
	if (sample_ == Sample::F32) {
		// For Windows' engine: float, exact for anything of 24 bits or fewer.
		for (size_t i = 0; i < samples; ++i) {
			float v = 0.0f;
			if (fmt_.pcm == PcmFormat::S16) {
				int16_t s;
				std::memcpy(&s, in + i * 2, 2);
				v = (float)s / 32768.0f;
			} else if (fmt_.pcm == PcmFormat::S32) {
				int32_t s;
				std::memcpy(&s, in + i * 4, 4);
				v = (float)((double)s / 2147483648.0);
			} else {
				v = (float)read_float_sample(in, i, fmt_.pcm);
			}
			uint32_t u;
			std::memcpy(&u, &v, 4);
			out[i * 4] = (uint8_t)u;
			out[i * 4 + 1] = (uint8_t)(u >> 8);
			out[i * 4 + 2] = (uint8_t)(u >> 16);
			out[i * 4 + 3] = (uint8_t)(u >> 24);
		}
		return;
	}
	// A 32-bit value with the audio at the top, written in the device's layout (little-endian).
	const auto put = [&](size_t i, int32_t v) {
		const auto u = (uint32_t)v;
		if (sample_ == Sample::S16) {
			out[i * 2] = (uint8_t)(u >> 16);
			out[i * 2 + 1] = (uint8_t)(u >> 24);
		} else if (sample_ == Sample::S24_3) {
			out[i * 3] = (uint8_t)(u >> 8);
			out[i * 3 + 1] = (uint8_t)(u >> 16);
			out[i * 3 + 2] = (uint8_t)(u >> 24);
		} else {
			out[i * 4] = (uint8_t)u;
			out[i * 4 + 1] = (uint8_t)(u >> 8);
			out[i * 4 + 2] = (uint8_t)(u >> 16);
			out[i * 4 + 3] = (uint8_t)(u >> 24);
		}
	};
	switch (fmt_.pcm) {
	case PcmFormat::S16:
		for (size_t i = 0; i < samples; ++i) {
			int16_t v;
			std::memcpy(&v, in + i * 2, 2);
			put(i, (int32_t)((uint32_t)(uint16_t)v << 16));
		}
		break;
	case PcmFormat::S32:
		for (size_t i = 0; i < samples; ++i) {
			int32_t v;
			std::memcpy(&v, in + i * 4, 4);
			put(i, v);
		}
		break;
	case PcmFormat::F32:
	case PcmFormat::F64: break;   // queued as-is in write() and converted at playback
	}
}

bool WasapiOutput::push(const uint8_t* data, size_t bytes, const std::atomic<bool>& abort) {
	StallWatch feeds;
	while (bytes > 0) {
		if (abort.load() || failed_.load()) return false;
		const uint64_t w = wpos_.load(std::memory_order_relaxed);
		const uint64_t r = rpos_.load(std::memory_order_acquire);
		const size_t filled = (size_t)(w - r);
		size_t space = filled >= fill_limit_ ? 0 : fill_limit_ - filled;
		space -= space % stride_;
		if (space == 0) {
			// Full, and the device has taken nothing for eight seconds while it should: it hangs.
			if (feeds.stalled(!paused_, (uint64_t)last_fed_ms_.load(), now_ms(), 8000)) {
				fail("the output stopped taking audio (was the device unplugged or switched off?)");
				return false;
			}
			std::this_thread::sleep_for(std::chrono::milliseconds(5));
			continue;
		}
		const size_t n = std::min(space, bytes);
		data += ring_.write(w, data, n);
		wpos_.store(w + n, std::memory_order_release);
		bytes -= n;
		started_ = true;
	}
	return true;
}

bool WasapiOutput::write(const uint8_t* data, size_t bytes, const std::atomic<bool>& abort) {
	if (!thread_.joinable() || failed_) return false;
	draining_ = false;
	carry_.insert(carry_.end(), data, data + bytes);
	const size_t whole = carry_.size() - carry_.size() % in_group_;
	if (whole == 0) return true;
	// Queue floating samples before integer conversion. Gain can still
	// change between this write and the instant the samples are heard.
	if (!ring_.stores_float()) convert(carry_.data(), whole);
	const bool ok = ring_.stores_float() ? push(carry_.data(), whole / in_group_ * stride_, abort)
	                                     : push(scratch_.data(), scratch_.size(), abort);
	carry_.erase(carry_.begin(), carry_.begin() + (ptrdiff_t)whole);
	return ok;
}

void WasapiOutput::finish() {
	if (!thread_.joinable()) return;
	if (!carry_.empty() && transport_ == Transport::Dop) {
		// Complete the last frame with DSD silence, if there is room for it (a few microseconds).
		carry_.resize(carry_.size() + (in_group_ - carry_.size() % in_group_) % in_group_, 0x69);
		convert(carry_.data(), carry_.size());
		const uint64_t w = wpos_.load(), r = rpos_.load();
		if (ring_.size() - (size_t)(w - r) >= scratch_.size()) {
			ring_.write(w, scratch_.data(), scratch_.size());
			wpos_.store(w + scratch_.size());
		}
	}
	carry_.clear();
	draining_ = true;
}

bool WasapiOutput::finished() const { return !thread_.joinable() || failed_.load() || (draining_.load() && drained_to_.load() == wpos_.load()); }

void WasapiOutput::discard() {
	carry_.clear();
	if (!thread_.joinable()) return;
	started_ = false;
	volume_.settle();
	discard_to_ = wpos_.load();
	discard_req_ = true;
	for (int i = 0; i < 100 && discard_req_.load() && !failed_.load(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(5));
	if (failed_.load()) {
		// No device thread to do it: the queue is emptied here.
		rpos_.store(wpos_.load());
		delay_frames_ = 0;
		discard_req_ = false;
	}
	volume_.fade_reset();   // what is written next starts at full level, unless begin_softly() follows
}

void WasapiOutput::set_paused(bool paused) {
	if (!paused) volume_.settle();   // a volume set during the pause is there at once
	paused_ = paused;
}

bool WasapiOutput::set_gain(double linear) {
	gain_ = linear;
	if (!thread_.joinable()) return true;   // it is there for the stream to come
	if (transport_ != Transport::Pcm) return linear == 1.0;
	volume_.set_gain(linear);
	return true;
}

void WasapiOutput::begin_softly() {
	if (thread_.joinable() && transport_ == Transport::Pcm) volume_.fade_in();
}

uint64_t WasapiOutput::played_bytes() const {
	// What the device thread has handed over, less what the device has not played yet.
	const uint64_t handed = rpos_.load();
	const int64_t pending = std::max<int64_t>(delay_frames_.load(), 0) * (int64_t)stride_;
	return given(pending >= (int64_t)handed ? 0 : handed - (uint64_t)pending);
}

double WasapiOutput::starved_seconds() const {
	const double per_second = (double)rate_ * (double)stride_;
	return per_second > 0 ? (double)starved_bytes_.load() / per_second : 0.0;
}

DeviceCaps WasapiOutput::capabilities() const {
	if (have_caps_) return caps_;
	DeviceCaps caps;
	with_com([&] {
		Com<IMMDeviceEnumerator> enumerator;
		if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator), enumerator.raw()))) return;
		Com<IMMDevice> device;
		const HRESULT hr = id_.empty() ? enumerator->GetDefaultAudioEndpoint(eRender, eConsole, device.out()) : enumerator->GetDevice(wide(id_).c_str(), device.out());
		if (FAILED(hr)) return;
		describe(device.p, read_endpoint(device.p), exclusive_, caps);
	});
	if (caps.rates.empty()) return caps;   // busy or gone: asked again next time
	caps_ = caps;
	have_caps_ = true;
	return caps_;
}

OutputPath WasapiOutput::path() const {
	PathFacts f;
	{
		std::lock_guard lock(text_mutex_);
		f = facts_;
	}
	if (transport_ == Transport::Pcm) {
		f.own_gain = volume_.gain();
		f.own_bits = volume_.working_bits();
		f.own_shaped = volume_.working_shaped();
		f.own_reduces = volume_.reducing();
	}
	return describe_path(f, !exclusive_ ? fact(Phrase::WindowsShared) : f.hardware ? fact(Phrase::WindowsExclusive) : Fact());
}

std::vector<DeviceCaps> list_wasapi_outputs(bool exclusive, std::string* why) {
	std::vector<DeviceCaps> out;
	std::string problem;
	with_com([&] {
		Com<IMMDeviceEnumerator> enumerator;
		HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator), enumerator.raw());
		if (FAILED(hr)) {
			problem = "Windows' list of sound devices cannot be read (" + hr_words(hr) + ")";
			return;
		}
		std::string default_id;
		{
			Com<IMMDevice> device;
			if (SUCCEEDED(enumerator->GetDefaultAudioEndpoint(eRender, eConsole, device.out()))) default_id = read_endpoint(device.p).id;
		}
		Com<IMMDeviceCollection> devices;
		if (FAILED(hr = enumerator->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, devices.out()))) {
			problem = "Windows' list of sound devices cannot be read (" + hr_words(hr) + ")";
			return;
		}
		UINT count = 0;
		devices->GetCount(&count);
		for (UINT i = 0; i < count; ++i) {
			Com<IMMDevice> device;
			if (FAILED(devices->Item(i, device.out()))) continue;
			const Endpoint e = read_endpoint(device.p);
			DeviceCaps caps;
			describe(device.p, e, exclusive, caps);
			caps.is_default = !default_id.empty() && e.id == default_id;
			out.push_back(std::move(caps));
		}
		if (out.empty()) problem = "Windows knows no sound output that is switched on and connected";
	});
	if (why) *why = problem;
	return out;
}

namespace {

const PROPERTYKEY kAdapterName = {{0x026e516e, 0xb814, 0x414b, {0x83, 0xcd, 0x85, 0x6d, 0x6f, 0xef, 0x48, 0x22}}, 2};

const char* form_factor_words(UINT f) {
	switch (f) {
	case 0: return "remote network device";
	case 1: return "loudspeakers";
	case 2: return "line level";
	case 3: return "headphones";
	case 4: return "microphone";
	case 5: return "headset";
	case 6: return "handset";
	case 7: return "unknown digital passthrough";
	case 8: return "S/PDIF";
	case 9: return "HDMI or DisplayPort (a screen or a receiver)";
	case 10: return "unknown";
	default: return "not said";
	}
}

std::string wave_words(const WAVEFORMATEX* w) {
	const WaveInfo i = info_of(w);
	if (!i.ok) return "not said";
	char text[160];
	std::snprintf(text, sizeof text, "%s %u bits (%u valid), %s, %u Hz", i.is_float ? "float" : "integer", i.bits, i.valid, mask_words(i.channels, i.given_mask).c_str(), i.rate);
	return text;
}

}  // namespace

std::string wasapi_report(const std::string& id) {
	std::string out = "WASAPI, device " + (id.empty() ? std::string("(the default)") : id) + "\n";
	with_com([&] {
		Com<IMMDeviceEnumerator> enumerator;
		HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator), enumerator.raw());
		if (FAILED(hr)) {
			out += "  Windows' list of sound devices cannot be read (" + hr_words(hr) + ")\n";
			return;
		}
		Com<IMMDevice> device;
		hr = id.empty() ? enumerator->GetDefaultAudioEndpoint(eRender, eConsole, device.out()) : enumerator->GetDevice(wide(id).c_str(), device.out());
		if (FAILED(hr)) {
			out += "  The device cannot be found (" + hr_words(hr) + ")\n";
			return;
		}
		const Endpoint e = read_endpoint(device.p);
		out += "  Name: " + e.name + "\n";
		out += "  On the bus: " + (e.enumerator.empty() ? std::string("not said") : e.enumerator) + (e.bluetooth() ? " (Bluetooth)" : e.hardware() ? " (hardware)" : " (made by software, or not said)") + "\n";
		out += std::string("  Kind: ") + form_factor_words(e.form_factor) + "\n";
		out += std::string("  Windows' sound effects: ") + (e.effects_off == 1 ? "switched off for it" : e.effects_off == 0 ? "on (they cannot be checked from here)" : "it does not say") + "\n";
		Com<IPropertyStore> props;
		if (SUCCEEDED(device->OpenPropertyStore(STGM_READ, props.out()))) {
			PROPVARIANT v;
			PropVariantInit(&v);
			if (SUCCEEDED(props->GetValue(kAdapterName, &v)) && v.vt == VT_LPWSTR) out += "  Adapter: " + utf8(v.pwszVal) + "\n";
			PropVariantClear(&v);
			PropVariantInit(&v);
			if (SUCCEEDED(props->GetValue(kEngineDeviceFormat, &v)) && v.vt == VT_BLOB && v.blob.cbSize >= sizeof(WAVEFORMATEX))
				out += "  The engine runs the device at: " + wave_words(reinterpret_cast<const WAVEFORMATEX*>(v.blob.pBlobData)) + "\n";
			PropVariantClear(&v);
		}
		Com<IAudioClient> client;
		if (SUCCEEDED(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, client.raw()))) {
			WAVEFORMATEX* mix = nullptr;
			if (SUCCEEDED(client->GetMixFormat(&mix))) {
				out += "  The engine mixes in: " + wave_words(mix) + "\n";
				CoTaskMemFree(mix);
			}
			REFERENCE_TIME shared_period = 0, shortest = 0;
			if (SUCCEEDED(client->GetDevicePeriod(&shared_period, &shortest)))
				out += "  Periods: " + std::to_string(shared_period / 10000.0) + " ms shared, " + std::to_string(shortest / 10000.0) + " ms at the shortest\n";
			// What it takes to itself (exclusive mode), every form asked for at each rate, with
			// Windows' answer where nothing was taken: what a report of a device that plays no
			// way but the shared one needs.
			WAVEFORMATEX* raw = nullptr;
			if (SUCCEEDED(client->GetMixFormat(&raw))) {
				const WaveInfo mix = info_of(raw);
				CoTaskMemFree(raw);
				const WaveInfo engine = engine_format(device.p);
				const uint32_t channels = mix.channels ? mix.channels : 2;
				out += "  Asked to itself (exclusive mode), " + std::to_string(channels) + " channels:\n";
				using S = WasapiOutput::Sample;
				for (uint32_t rate : kRates) {
					std::vector<std::string> taken, tried_all;
					HRESULT last = S_OK;
					for (S smp : {S::S32, S::S32_24, S::S24_3, S::S16}) {
						std::vector<std::string> tried;
						last = ask_exclusive(client.p, smp, rate, channels, mix.mask, mix, engine, nullptr, &tried);
						if (last == S_OK) taken.push_back(tried.back());
						tried_all.insert(tried_all.end(), tried.begin(), tried.end());
						if (last == AUDCLNT_E_DEVICE_IN_USE || last == AUDCLNT_E_EXCLUSIVE_MODE_NOT_ALLOWED || last == AUDCLNT_E_DEVICE_INVALIDATED) break;
					}
					if (last == AUDCLNT_E_DEVICE_IN_USE || last == AUDCLNT_E_EXCLUSIVE_MODE_NOT_ALLOWED || last == AUDCLNT_E_DEVICE_INVALIDATED) {
						out += "    " + hr_words(last) + "\n";
						break;
					}
					std::string line;
					for (const std::string& t : tried_all) line += (line.empty() ? "" : "; ") + t;
					out += "    " + khz(rate) + ": " + (taken.empty() ? "nothing taken: " : "") + line + "\n";
				}
			}
		}
	});
	return out;
}

}  // namespace arietta
