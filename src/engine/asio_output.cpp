// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// The ASIO® output (asio_output.h). ASIO is a registered trademark of Steinberg Media
// Technologies GmbH.
#include "engine/asio_output.h"

#include <windows.h>
#include <objbase.h>

#include "asiosys.h"
#include "asio.h"
#include "iasiodrv.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <future>
#include <map>

namespace arietta {

namespace {

int64_t now_ms() {
	return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

int64_t now_us() {
	return std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

std::string utf8(const wchar_t* text, size_t length) {
	if (length == 0) return {};
	const int n = WideCharToMultiByte(CP_UTF8, 0, text, (int)length, nullptr, 0, nullptr, nullptr);
	std::string out((size_t)std::max(n, 0), '\0');
	if (n > 0) WideCharToMultiByte(CP_UTF8, 0, text, (int)length, out.data(), n, nullptr, nullptr);
	return out;
}

std::wstring wide(const std::string& text) {
	if (text.empty()) return {};
	const int n = MultiByteToWideChar(CP_UTF8, 0, text.data(), (int)text.size(), nullptr, 0);
	std::wstring out((size_t)std::max(n, 0), L'\0');
	if (n > 0) MultiByteToWideChar(CP_UTF8, 0, text.data(), (int)text.size(), out.data(), n);
	return out;
}

std::string khz(double rate) {
	char text[32];
	if (rate >= 1000000) std::snprintf(text, sizeof text, "%.4g MHz", rate / 1e6);
	else std::snprintf(text, sizeof text, "%.1f kHz", rate / 1000.0);
	return text;
}

// A string value of a registry key, or empty.
std::string registry_text(HKEY key, const wchar_t* name) {
	wchar_t value[512];
	DWORD bytes = sizeof value - sizeof(wchar_t);
	DWORD type = 0;
	if (RegQueryValueExW(key, name, nullptr, &type, (BYTE*)value, &bytes) != ERROR_SUCCESS || (type != REG_SZ && type != REG_EXPAND_SZ)) return {};
	size_t length = bytes / sizeof(wchar_t);
	while (length > 0 && value[length - 1] == L'\0') --length;
	return utf8(value, length);
}

// Whether a COM class has a library registered for it (drivers uninstalled badly leave their
// entry under ASIO behind).
bool class_registered(const std::string& clsid) {
	const std::wstring path = L"CLSID\\" + wide(clsid) + L"\\InprocServer32";
	HKEY key = nullptr;
	if (RegOpenKeyExW(HKEY_CLASSES_ROOT, path.c_str(), 0, KEY_READ, &key) != ERROR_SUCCESS) return false;
	RegCloseKey(key);
	return true;
}

// The driver a program has at a time, and whose it is: its callbacks say nothing of that.
std::mutex g_mutex;
std::string g_driver;                       // under g_mutex: the driver an output has now
std::atomic<AsioOutput*> g_live{nullptr};   // the output whose callbacks come now

bool claim(const std::string& driver) {
	std::lock_guard lock(g_mutex);
	if (!g_driver.empty()) return false;
	g_driver = driver;
	return true;
}

void let_go() {
	g_live.store(nullptr, std::memory_order_release);
	std::lock_guard lock(g_mutex);
	g_driver.clear();
}

bool in_use(const std::string& driver) {
	std::lock_guard lock(g_mutex);
	return !g_driver.empty() && g_driver == driver;
}

// What each driver said it takes when it was last asked in this program (to play, or by
// --outputs), so that a listing by names alone can say it too: the app lists drivers without
// loading them, and said nothing of DSD for a driver it had played DSD through (2026-12-13).
std::map<std::string, DeviceCaps> g_said;   // under g_mutex

void note_said(const std::string& driver, const DeviceCaps& caps) {
	if (caps.rates.empty() && caps.dsd_rates.empty()) return;
	std::lock_guard lock(g_mutex);
	g_said[driver] = caps;
}

bool said_before(const std::string& driver, DeviceCaps& caps) {
	std::lock_guard lock(g_mutex);
	const auto it = g_said.find(driver);
	if (it == g_said.end()) return false;
	caps = it->second;
	return true;
}

void cb_switch(ASIOInt32 index, ASIOBool) {
	if (AsioOutput* o = g_live.load(std::memory_order_acquire)) o->on_buffer(index);
}

ASIOTime* cb_switch_time(ASIOTime* params, ASIOInt32 index, ASIOBool) {
	if (AsioOutput* o = g_live.load(std::memory_order_acquire)) o->on_buffer(index);
	return params;
}

void cb_rate(ASIOSampleRate rate) {
	if (AsioOutput* o = g_live.load(std::memory_order_acquire)) o->on_rate(rate);
}

ASIOInt32 cb_message(ASIOInt32 selector, ASIOInt32 value, void*, double*) {
	if (AsioOutput* o = g_live.load(std::memory_order_acquire)) return (ASIOInt32)o->on_message(selector, value);
	if (selector == kAsioEngineVersion) return 2;
	return 0;
}

ASIOCallbacks g_callbacks = {cb_switch, cb_rate, cb_message, cb_switch_time};

// A driver loaded and started (init) on this thread, let go of with the object.
struct Loaded {
	IASIO* p = nullptr;
	Loaded() = default;
	Loaded(const Loaded&) = delete;
	Loaded& operator=(const Loaded&) = delete;
	~Loaded() {
		if (p) p->Release();
	}
};

std::string error_message(IASIO* d) {
	char text[kASIOErrorMessageLength + 1] = {};
	d->getErrorMessage(text);
	text[kASIOErrorMessageLength] = '\0';
	return text;
}

// Loads the driver `name` into `out`, or says why not. COM must be up on this thread.
bool load(const std::string& name, Loaded& out, std::string& why) {
	std::string found;
	for (const AsioDriver& d : asio_drivers())
		if (d.name == name) found = d.clsid;
	if (found.empty()) {
		why = "there is no ASIO® driver called \"" + name + "\" (uninstalled?)";
		return false;
	}
	CLSID clsid{};
	if (FAILED(CLSIDFromString(wide(found).c_str(), &clsid))) {
		why = "the ASIO® driver \"" + name + "\" is registered wrongly";
		return false;
	}
	// ASIO's own way: the class id asked for as the interface too.
	void* p = nullptr;
	const HRESULT hr = CoCreateInstance(clsid, nullptr, CLSCTX_INPROC_SERVER, clsid, &p);
	if (FAILED(hr) || !p) {
		char text[96];
		std::snprintf(text, sizeof text, "the ASIO® driver \"%s\" could not be loaded (0x%08lX)", name.c_str(), (unsigned long)hr);
		why = text;
		return false;
	}
	out.p = static_cast<IASIO*>(p);
	if (!out.p->init(GetDesktopWindow())) {
		const std::string said = error_message(out.p);
		why = "the ASIO® driver \"" + name + "\" would not start" + (said.empty() ? std::string() : ": " + said);
		out.p->Release();
		out.p = nullptr;
		return false;
	}
	return true;
}

// Runs `work` on a thread of its own with COM in a single-threaded apartment, as ASIO drivers
// expect, and waits for it.
template <class F>
void in_driver_thread(F&& work) {
	std::thread t([&] {
		const HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
		work();
		if (SUCCEEDED(hr)) CoUninitialize();
	});
	t.join();
}

const uint32_t kPcmRates[] = {44100, 48000, 88200, 96000, 176400, 192000, 352800, 384000, 705600, 768000};
const uint32_t kDsdRates[] = {2822400, 3072000, 5644800, 6144000, 11289600, 12288000, 22579200, 24576000};

bool set_mode(IASIO* d, bool dsd) {
	ASIOIoFormat io{};
	io.FormatType = dsd ? kASIODSDFormat : kASIOPCMFormat;
	return d->future(kAsioSetIoFormat, &io) == ASE_SUCCESS;
}

bool can_do_dsd(IASIO* d) {
	ASIOIoFormat io{};
	io.FormatType = kASIODSDFormat;
	return d->future(kAsioCanDoIoFormat, &io) == ASE_SUCCESS;
}

AsioSample first_output_type(IASIO* d) {
	ASIOChannelInfo info{};
	info.channel = 0;
	info.isInput = ASIOFalse;
	if (d->getChannelInfo(&info) != ASE_OK) return AsioSample::Unknown;
	return asio_sample_of(info.type);
}

// What the driver takes: asked of a loaded driver. DSD rates only where it says it does DSD,
// asked in its DSD mode, which is left again at once.
DeviceCaps ask_caps(IASIO* d, const std::string& name) {
	DeviceCaps caps;
	caps.id = name;
	caps.name = name;
	caps.hardware = true;
	ASIOInt32 ins = 0, outs = 0;
	if (d->getChannels(&ins, &outs) != ASE_OK || outs <= 0) return caps;
	const AsioSample type = first_output_type(d);
	for (uint32_t rate : kPcmRates)
		if (d->canSampleRate(rate) == ASE_OK) caps.rates.push_back(rate);
	if (type != AsioSample::Unknown && !asio_sample_dsd(type)) {
		caps.formats = {asio_sample_name(type)};
		caps.max_bits = asio_sample_float(type) ? (asio_sample_bytes(type) == 8 ? 32u : 24u) : asio_sample_bits(type);
	}
	const uint32_t two = (uint32_t)std::min<ASIOInt32>(outs, 2);
	caps.channels = two;
	DeviceLayout layout;
	layout.channels = two;
	layout.speakers[0] = two == 1 ? Channel::FC : Channel::FL;
	if (two == 2) layout.speakers[1] = Channel::FR;
	caps.layouts.push_back(layout);
	if (outs > 2) caps.part = std::to_string(outs) + " outputs: two channels play on outputs 1 and 2";
	if (can_do_dsd(d) && set_mode(d, true)) {
		const AsioSample dsd = first_output_type(d);
		if (asio_sample_dsd(dsd))
			for (uint32_t rate : kDsdRates)
				if (d->canSampleRate(rate) == ASE_OK) caps.dsd_rates.push_back(rate);
		set_mode(d, false);
	}
	return caps;
}

// Drivers that are no driver of a device's maker but hand the sound on to something else: what
// they do with it cannot be seen from here.
std::string what_lies_behind(const std::string& driver) {
	std::string folded = driver;
	for (char& c : folded) c = (char)std::tolower((unsigned char)c);
	const auto has = [&](const char* word) { return folded.find(word) != std::string::npos; };
	if (has("flexasio")) return "what " + driver + " does with the sound (it hands it on to Windows' own sound system)";
	if (has("asio2wasapi")) return "what " + driver + " does with the sound (it hands it on to Windows' audio engine)";
	if (has("asio4all") || has("asio2ks")) return "what " + driver + " does with the sound (no driver of the device's maker: it reaches the device through Windows' kernel streaming)";
	if (has("wineasio")) return "what " + driver + " does with the sound (it hands it on to JACK)";
	if (has("voicemeeter")) return "what " + driver + " does with the sound (a mixer)";
	if (has("realtek")) return "what " + driver + " does with the sound (it hands it on to Windows' own sound system)";
	return {};
}

}  // namespace

std::vector<AsioDriver> asio_drivers(std::string* why) {
	std::vector<AsioDriver> out;
	HKEY root = nullptr;
	if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\ASIO", 0, KEY_READ, &root) != ERROR_SUCCESS) {
		if (why) *why = "no ASIO® driver is installed";
		return out;
	}
	for (DWORD i = 0;; ++i) {
		wchar_t name[256];
		DWORD length = 255;
		const LONG r = RegEnumKeyExW(root, i, name, &length, nullptr, nullptr, nullptr, nullptr);
		if (r == ERROR_NO_MORE_ITEMS) break;
		if (r != ERROR_SUCCESS) continue;
		HKEY key = nullptr;
		if (RegOpenKeyExW(root, name, 0, KEY_READ, &key) != ERROR_SUCCESS) continue;
		AsioDriver d;
		d.name = utf8(name, length);
		d.clsid = registry_text(key, L"CLSID");
		d.description = registry_text(key, L"Description");
		RegCloseKey(key);
		if (d.clsid.empty() || !class_registered(d.clsid)) continue;
		out.push_back(std::move(d));
	}
	RegCloseKey(root);
	std::sort(out.begin(), out.end(), [](const AsioDriver& a, const AsioDriver& b) { return a.name < b.name; });
	if (out.empty() && why) *why = "no ASIO® driver is installed";
	return out;
}

std::vector<DeviceCaps> list_asio_outputs(bool ask, std::string* why) {
	std::vector<DeviceCaps> out;
	for (const AsioDriver& d : asio_drivers(why)) {
		DeviceCaps caps;
		if (ask && !in_use(d.name)) {
			in_driver_thread([&] {
				Loaded loaded;
				std::string problem;
				if (load(d.name, loaded, problem)) caps = ask_caps(loaded.p, d.name);
				else caps.name = d.name + " (" + problem + ")";
			});
			note_said(d.name, caps);
		} else {
			said_before(d.name, caps);
		}
		caps.id = d.name;
		if (caps.name.empty()) caps.name = d.name;
		caps.hardware = what_lies_behind(d.name).empty();
		out.push_back(std::move(caps));
	}
	return out;
}

std::string asio_report(const std::string& driver) {
	std::string out = "ASIO® driver: " + driver + "\n";
	for (const AsioDriver& d : asio_drivers())
		if (d.name == driver) {
			out += "  Class " + d.clsid + "\n";
			if (!d.description.empty() && d.description != d.name) out += "  Described as \"" + d.description + "\"\n";
		}
	if (in_use(driver)) return out + "  It plays now, so it is not asked anything more.\n";
	in_driver_thread([&] {
		Loaded loaded;
		std::string why;
		if (!load(driver, loaded, why)) {
			out += "  " + why + "\n";
			return;
		}
		IASIO* d = loaded.p;
		char name[kASIODriverNameLength + 1] = {};
		d->getDriverName(name);
		char text[256];
		std::snprintf(text, sizeof text, "  Calls itself \"%s\", version %ld\n", name, (long)d->getDriverVersion());
		out += text;
		ASIOInt32 ins = 0, outs = 0;
		if (d->getChannels(&ins, &outs) == ASE_OK) {
			std::snprintf(text, sizeof text, "  %ld outputs, %ld inputs\n", (long)outs, (long)ins);
			out += text;
		}
		for (ASIOInt32 c = 0; c < outs && c < 16; ++c) {
			ASIOChannelInfo info{};
			info.channel = c;
			info.isInput = ASIOFalse;
			if (d->getChannelInfo(&info) != ASE_OK) continue;
			info.name[kASIOChannelInfoNameLength - 1] = '\0';
			const AsioSample s = asio_sample_of(info.type);
			std::snprintf(text, sizeof text, "    output %ld \"%s\": %s (ASIO's type %ld)\n", (long)c + 1, info.name,
			              s == AsioSample::Unknown ? "not a type Arietta writes" : asio_sample_name(s), (long)info.type);
			out += text;
		}
		if (outs > 16) out += "    ...\n";
		ASIOSampleRate now = 0;
		if (d->getSampleRate(&now) == ASE_OK) out += "  Runs at " + khz(now) + " now\n";
		std::string rates;
		for (uint32_t rate : kPcmRates)
			if (d->canSampleRate(rate) == ASE_OK) rates += (rates.empty() ? "" : ", ") + khz(rate);
		out += "  Takes PCM at " + (rates.empty() ? std::string("none of the usual rates") : rates) + "\n";
		// Its DSD rates are not asked: that would switch it into DSD mode.
		out += can_do_dsd(d) ? "  Says it does native DSD (its rates are asked only when DSD plays)\n" : "  Does no native DSD\n";
		ASIOInt32 least = 0, most = 0, preferred = 0, step = 0;
		if (d->getBufferSize(&least, &most, &preferred, &step) == ASE_OK) {
			std::snprintf(text, sizeof text, "  Buffer: %ld frames as it prefers (%ld to %ld, in steps of %ld)\n", (long)preferred, (long)least, (long)most, (long)step);
			out += text;
		}
		ASIOInt32 in_latency = 0, out_latency = 0;
		if (d->getLatencies(&in_latency, &out_latency) == ASE_OK) {
			std::snprintf(text, sizeof text, "  Output latency: %ld frames\n", (long)out_latency);
			out += text;
		}
		ASIOClockSource clocks[8] = {};
		ASIOInt32 count = 8;
		if (d->getClockSources(clocks, &count) == ASE_OK && count > 0) {
			std::string names;
			for (ASIOInt32 i = 0; i < count && i < 8; ++i) {
				clocks[i].name[kASIOClockSourceNameLength - 1] = '\0';
				names += (names.empty() ? "" : ", ") + std::string(clocks[i].name) + (clocks[i].isCurrentSource ? " (in use)" : "");
			}
			out += "  Clocks: " + names + "\n";
		}
		if (const std::string behind = what_lies_behind(driver); !behind.empty()) out += "  Not checked: " + behind + "\n";
	});
	return out;
}

struct AsioOpenRequest {
	std::promise<std::string> result;
};

AsioOutput::AsioOutput(std::string driver) : driver_(std::move(driver)) {}

AsioOutput::~AsioOutput() { close(); }

std::string AsioOutput::last_error() const {
	std::lock_guard lock(text_mutex_);
	return error_;
}

void AsioOutput::fail(const std::string& text, bool retry) {
	// The driver by its name: a listener may have several.
	std::string named = text;
	const std::string plain = "the ASIO® driver";
	if (named.rfind(plain, 0) == 0) named = plain + " “" + driver_ + "”" + named.substr(plain.size());
	{
		std::lock_guard lock(text_mutex_);
		if (error_.empty()) error_ = named;
	}
	retry_ = retry;
	failed_ = true;
}

bool AsioOutput::open(const AudioFormat& fmt, std::string* error) {
	close();
	fmt_ = fmt;
	const auto refuse = [&](const std::string& why) {
		if (error) *error = why;
		return false;
	};
	if (fmt.kind == SampleKind::Coded) return refuse("streams for a receiver to decode do not go through an ASIO® driver");
	if (fmt.channels == 0 || fmt.channels > 2) return refuse("the ASIO® output takes one or two channels, and the audio has " + std::to_string(fmt.channels));
	transport_ = Transport::Pcm;
	if (fmt.kind == SampleKind::DSD) {
		if (dop_only_) {
			if (fmt.rate % 16 != 0) return refuse("this DSD rate cannot be sent as DSD over PCM");
			transport_ = Transport::Dop;
		} else {
			transport_ = Transport::NativeDsd;
		}
	}
	quit_ = failed_ = retry_ = paused_ = discard_req_ = false;
	started_ = draining_ = drained_ = running_ = false;
	reset_asked_ = latencies_changed_ = false;
	held_ = false;
	quiet_ = true;
	rate_said_ = 0.0;
	wpos_ = rpos_ = 0;
	starved_bytes_ = 0;
	last_fed_ms_ = now_ms();
	place_rpos_ = 0;
	place_pending_ = 0;
	place_us_ = 0;
	carry_.clear();
	{
		std::lock_guard lock(text_mutex_);
		error_.clear();
		reset_words_.clear();
		facts_ = PathFacts{};
	}
	const auto attempt = [&]() -> std::string {
		wake_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
		auto request = std::make_shared<AsioOpenRequest>();
		std::future<std::string> answer = request->result.get_future();
		thread_ = std::thread([this, request] { run(request); });
		const std::string problem = answer.get();
		if (!problem.empty()) {
			thread_.join();
			CloseHandle((HANDLE)wake_);
			wake_ = nullptr;
		}
		return problem;
	};
	std::string problem = attempt();
	// Native DSD refused, and the listener says the DAC understands DSD over PCM: that, then.
	if (!problem.empty() && transport_ == Transport::NativeDsd && allow_dop_ && fmt.rate % 16 == 0) {
		transport_ = Transport::Dop;
		const std::string native = problem;
		problem = attempt();
		if (!problem.empty()) problem = native + "; and DSD over PCM: " + problem;
	}
	return problem.empty() ? true : refuse(problem);
}

void AsioOutput::close() {
	if (!thread_.joinable()) return;
	// Stopped in mid-music: what plays fades out first (the callback does it as part of discarding).
	if (transport_ == Transport::Pcm && started_.load() && running_.load() && !paused_.load() && !failed_.load() && rpos_.load() < wpos_.load()) discard();
	quit_ = true;
	SetEvent((HANDLE)wake_);
	thread_.join();
	CloseHandle((HANDLE)wake_);
	wake_ = nullptr;
}

void AsioOutput::run(std::shared_ptr<AsioOpenRequest> request) {
	const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
	const bool debug = std::getenv("ARIETTA_ASIO_DEBUG") != nullptr;
	Loaded loaded;
	bool claimed = false, buffers_made = false, started = false;
	const auto clean_up = [&] {
		if (started) loaded.p->stop();
		if (buffers_made) loaded.p->disposeBuffers();
		if (claimed) let_go();
		if (loaded.p) {
			loaded.p->Release();
			loaded.p = nullptr;
		}
		driver_object_ = nullptr;
		if (SUCCEEDED(com)) CoUninitialize();
	};
	const uint32_t channels = fmt_.channels;
	// ASIO's rate: DSD's in bits a second, DSD over PCM its carrier's.
	const double asio_rate = transport_ == Transport::Dop ? fmt_.rate / 16.0 : (double)fmt_.rate;
	const unsigned unit = transport_ == Transport::NativeDsd ? 8u : 1u;   // ASIO's samples in one of our frames

	const auto setup = [&]() -> std::string {
		if (FAILED(com) && com != RPC_E_CHANGED_MODE) return "Windows' COM could not be started for the ASIO® driver";
		if (!claim(driver_)) return "another ASIO® driver plays in Arietta now";
		claimed = true;
		std::string why;
		if (!load(driver_, loaded, why)) return why;
		IASIO* d = loaded.p;
		driver_object_ = d;
		// Its mode: DSD, or PCM (a driver that knows nothing of modes is in PCM).
		if (transport_ == Transport::NativeDsd) {
			if (!can_do_dsd(d) || !set_mode(d, true)) return "the ASIO® driver takes no native DSD";
		} else {
			set_mode(d, false);
		}
		if (d->canSampleRate(asio_rate) != ASE_OK) {
			if (transport_ == Transport::NativeDsd) return "the ASIO® driver takes no native DSD at " + khz(asio_rate);
			if (transport_ == Transport::Dop) return "the ASIO® driver does not take the carrier of DSD over PCM (" + khz(asio_rate) + ")";
			return "the ASIO® driver does not take " + khz(asio_rate);
		}
		ASIOSampleRate now = 0;
		if (d->getSampleRate(&now) != ASE_OK || now != asio_rate) {
			if (d->setSampleRate(asio_rate) != ASE_OK) return "the ASIO® driver would not be set to " + khz(asio_rate);
		}
		ASIOInt32 ins = 0, outs = 0;
		if (d->getChannels(&ins, &outs) != ASE_OK || outs < (ASIOInt32)channels) return "the device has " + std::to_string(outs) + " outputs";
		types_.assign(channels, AsioSample::Unknown);
		bool all_float32 = true;
		for (uint32_t c = 0; c < channels; ++c) {
			ASIOChannelInfo info{};
			info.channel = (ASIOInt32)c;
			info.isInput = ASIOFalse;
			if (d->getChannelInfo(&info) != ASE_OK) return "the ASIO® driver does not say what its outputs take";
			const AsioSample s = asio_sample_of(info.type);
			if (s == AsioSample::Unknown) return "the ASIO® driver takes samples of a kind Arietta does not write (ASIO's type " + std::to_string((long)info.type) + ")";
			if (asio_sample_dsd(s) != (transport_ == Transport::NativeDsd))
				return transport_ == Transport::NativeDsd ? "the ASIO® driver's DSD mode takes " + std::string(asio_sample_name(s)) : "the ASIO® driver takes DSD in its PCM mode";
			if (transport_ == Transport::Dop && (asio_sample_float(s) || asio_sample_bits(s) < 24))
				return "DSD over PCM needs 24 bits or more in whole numbers, and the ASIO® driver takes " + std::string(asio_sample_name(s));
			all_float32 = all_float32 && (s == AsioSample::Float32LSB || s == AsioSample::Float32MSB);
			types_[c] = s;
		}
		ring_float_ = transport_ == Transport::Pcm && all_float32;
		ASIOInt32 least = 0, most = 0, preferred = 0, step = 0;
		if (d->getBufferSize(&least, &most, &preferred, &step) != ASE_OK || preferred <= 0) return "the ASIO® driver names no buffer size";
		if (preferred % (ASIOInt32)unit != 0) return "the ASIO® driver's buffer is no whole number of bytes of DSD";
		buffer_frames_ = (size_t)preferred / unit;
		std::vector<ASIOBufferInfo> infos(channels);
		for (uint32_t c = 0; c < channels; ++c) {
			infos[c].isInput = ASIOFalse;
			infos[c].channelNum = (ASIOInt32)c;
		}
		g_live.store(this, std::memory_order_release);
		if (d->createBuffers(infos.data(), (ASIOInt32)channels, preferred, &g_callbacks) != ASE_OK) {
			const std::string said = error_message(d);
			return "the ASIO® driver would not make its buffers" + (said.empty() ? std::string() : ": " + said);
		}
		buffers_made = true;
		buffers_.assign(2 * (size_t)channels, nullptr);
		for (uint32_t c = 0; c < channels; ++c) {
			buffers_[2 * c] = infos[c].buffers[0];
			buffers_[2 * c + 1] = infos[c].buffers[1];
			if (!infos[c].buffers[0] || !infos[c].buffers[1]) return "the ASIO® driver made no buffers";
		}
		ASIOInt32 in_latency = 0, out_latency = 0;
		latency_frames_ = d->getLatencies(&in_latency, &out_latency) == ASE_OK && out_latency > 0 ? (size_t)out_latency / unit : buffer_frames_;
		post_output_ = d->outputReady() == ASE_OK;
		if (debug)
			std::fprintf(stderr, "[asio] %s: %s at %s, buffer of %zu frames, output latency %zu frames%s\n", driver_.c_str(), asio_sample_name(types_[0]),
			             khz(asio_rate).c_str(), buffer_frames_, latency_frames_.load(), post_output_ ? ", told when each buffer is ready" : "");

		// What the rest of the output works with.
		rate_ = transport_ == Transport::NativeDsd ? fmt_.rate / 8 : (uint32_t)asio_rate;
		sample_bytes_ = transport_ == Transport::NativeDsd ? 1 : 4;
		stride_ = sample_bytes_ * channels;
		in_group_ = transport_ == Transport::Dop ? 2 * (size_t)channels : fmt_.frame_bytes();
		dither_.reset();
		unsigned bits = 32;          // what the driver's samples carry (the fewest of its channels)
		for (AsioSample s : types_)
			if (!asio_sample_float(s)) bits = std::min(bits, asio_sample_bits(s));
		if (transport_ == Transport::Dop) {
			dop_packer_ = DopPacker(channels);
			dop_frames_ = 0;
		} else if (transport_ == Transport::Pcm) {
			if (fmt_.pcm == PcmFormat::F32 && !ring_float_ && bits < 32) dither_ = std::make_unique<Dither>(channels, bits, fmt_.rate);
			if (ring_float_) {
				volume_.configure(channels, rate_, VolumeKernel::Container::F32, fmt_.bits);
				volume_.set_carry_bits(24);   // a float carries 24 bits exactly
				volume_.set_device_bits(0);
			} else {
				volume_.configure(channels, rate_, VolumeKernel::Container::S32, fmt_.pcm == PcmFormat::F32 ? bits : std::min<unsigned>(fmt_.bits, bits));
				volume_.set_carry_bits(32);
				volume_.set_device_bits(bits);
			}
		}
		volume_.set_gain(transport_ == Transport::Pcm ? gain_.load() : 1.0);
		volume_.settle();
		lead_frames_ = lead_in_ > 0 ? (size_t)std::llround(std::min(lead_in_, 10.0) * rate_) : 0;
		const size_t per_second = (size_t)rate_ * stride_;
		ring_.assign(per_second * 5 / 2 / stride_ * stride_, 0);
		fill_limit_ = per_second * 2 / stride_ * stride_;
		head_start_ = std::min<size_t>(fill_limit_, (size_t)(rate_ * 0.15) * stride_);
		fade_frames_ = (size_t)(rate_ * 0.015) + 2;
		block_.assign(buffer_frames_ * stride_, 0);

		// The facts for the path line: they stand for the whole stream.
		PathFacts f;
		f.stream = fmt_;
		f.transport = transport_ == Transport::NativeDsd ? PathFacts::Transport::NativeDsd
		            : transport_ == Transport::Dop ? PathFacts::Transport::Dop : PathFacts::Transport::Pcm;
		if (transport_ == Transport::Dop) {
			f.stream = AudioFormat{};
			f.stream.kind = SampleKind::PCM;
			f.stream.rate = rate_;
			f.stream.channels = channels;
			f.stream.pcm = PcmFormat::S32;
			f.stream.bits = 24;
		}
		const AsioSample first = types_[0];
		f.dsd_layout = transport_ == Transport::NativeDsd ? asio_sample_name(first) : "";
		f.graph_rate = f.stream.rate;
		f.have_target = true;
		f.target = driver_;
		const std::string behind = what_lies_behind(driver_);
		f.hardware = true;
		if (!behind.empty()) f.unchecked.push_back(behind);
		f.have_device_format = true;
		f.device_is_dsd = transport_ == Transport::NativeDsd;
		f.device_format = asio_sample_name(first);
		f.device_rate = f.stream.rate;
		f.device_channels = channels;
		f.device_layout[0] = channels == 1 ? Channel::FC : Channel::FL;
		if (channels == 2) f.device_layout[1] = Channel::FR;
		f.device_bits = transport_ == Transport::NativeDsd ? 1 : asio_sample_float(first) ? (asio_sample_bytes(first) == 8 ? 32u : 24u) : bits;
		// Nothing of Windows' lies between: no volume in software, nothing mixed in.
		f.have_stream_volume = true;
		f.have_device_volume = true;
		if (transport_ == Transport::Dop) {
			const std::string blocker = dop_blocker(f, dop_trust_virtual_);
			if (!blocker.empty()) return "DSD over PCM is not possible: " + blocker;
		}
		{
			std::lock_guard lock(text_mutex_);
			facts_ = std::move(f);
		}

		// Silence in both halves; then it starts, the second half sounding first.
		cut_ = Cut::None;
		primed_ = held_faded_ = false;
		lead_left_ = lead_frames_;
		peeked_ = 0;
		fill_idle(block_.data(), buffer_frames_);
		if (transport_ == Transport::Dop) stamp_markers(block_.data(), buffer_frames_);
		for (uint32_t c = 0; c < channels; ++c)
			for (int half = 0; half < 2; ++half)
				asio_put_channel(types_[c], block_.data() + c * sample_bytes_, stride_, ring_float_, buffer_frames_, (uint8_t*)buffers_[2 * c + half]);
		idle_run_ = buffer_frames_;
		last_call_ms_ = now_ms();
		if (d->start() != ASE_OK) {
			const std::string said = error_message(d);
			return "the ASIO® driver would not start" + (said.empty() ? std::string() : ": " + said);
		}
		started = true;
		return {};
	};
	const std::string problem = setup();
	if (!problem.empty()) {
		if (debug) std::fprintf(stderr, "[asio] %s\n", problem.c_str());
		clean_up();
		request->result.set_value(problem);
		return;
	}
	request->result.set_value({});

	// The thread waits here, with the driver's messages (if any) seen to, and does what the
	// callback must not: stop and start the driver, notice that it went silent or asked to be
	// started again.
	IASIO* d = loaded.p;
	const int64_t hold_ms = transport_ != Transport::Pcm || lead_frames_ > 0 ? 600'000 : 500;
	bool stopped = false;
	HANDLE wake = (HANDLE)wake_;
	while (!quit_.load()) {
		MsgWaitForMultipleObjects(1, &wake, FALSE, 50, QS_ALLINPUT);
		MSG msg;
		while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
			TranslateMessage(&msg);
			DispatchMessageW(&msg);
		}
		if (quit_.load()) break;
		if (reset_asked_.load()) {
			std::string words;
			{
				std::lock_guard lock(text_mutex_);
				words = reset_words_;
			}
			if (debug) std::fprintf(stderr, "[asio] %s\n", words.c_str());
			fail(words, true);
			break;
		}
		if (latencies_changed_.exchange(false)) {
			ASIOInt32 in_latency = 0, out_latency = 0;
			if (d->getLatencies(&in_latency, &out_latency) == ASE_OK && out_latency > 0) latency_frames_ = (size_t)out_latency / unit;
		}
		if (!stopped) {
			// A driver that has not asked for audio for two seconds while it runs is gone.
			if (now_ms() - last_call_ms_.load() > 2000) {
				fail("the ASIO® driver stopped asking for audio (was the device unplugged or switched off?)");
				break;
			}
			// A pause that has gone on long enough stops the driver; DSD keeps the DAC in its mode for ten minutes.
			if (held_.load() && now_ms() - held_since_.load() >= hold_ms && quiet_.load()) {
				d->stop();
				stopped = true;
				if (debug) std::fprintf(stderr, "[asio] the driver is stopped during the pause\n");
			}
			continue;
		}
		// Stopped: requests are carried out without the callback.
		if (discard_req_.load()) finish_discard();
		if (paused_.load()) {
			if (draining_.load() && rpos_.load() == wpos_.load()) drained_ = true;
			continue;
		}
		// The end of the pause: silence in both halves again, then the driver starts behind the lead.
		fill_idle(block_.data(), buffer_frames_);
		if (transport_ == Transport::Dop) stamp_markers(block_.data(), buffer_frames_);
		for (uint32_t c = 0; c < channels; ++c)
			for (int half = 0; half < 2; ++half)
				asio_put_channel(types_[c], block_.data() + c * sample_bytes_, stride_, ring_float_, buffer_frames_, (uint8_t*)buffers_[2 * c + half]);
		idle_run_ = buffer_frames_;
		lead_left_ = lead_frames_;
		last_call_ms_ = now_ms();
		if (d->start() != ASE_OK) {
			fail("the ASIO® driver would not start again after the pause");
			break;
		}
		stopped = false;
		if (debug) std::fprintf(stderr, "[asio] the driver starts again after a long pause\n");
	}
	if (stopped) started = false;
	clean_up();
}

void AsioOutput::on_rate(double rate) {
	// Changed from outside (its own control panel, a clock it follows): what plays was meant for
	// another rate. Opened again, it plays at the rate it is set to now (the player resamples).
	const double meant = transport_ == Transport::Dop ? fmt_.rate / 16.0 : (double)fmt_.rate;
	if (rate == meant) return;
	{
		std::lock_guard lock(text_mutex_);
		reset_words_ = rate > 0 ? "the ASIO® driver now runs at " + khz(rate) + ", set from outside Arietta" : "the ASIO® driver lost its clock";
	}
	reset_asked_ = true;
	SetEvent((HANDLE)wake_);
}

long AsioOutput::on_message(long selector, long value) {
	switch (selector) {
	case kAsioSelectorSupported:
		return value == kAsioEngineVersion || value == kAsioResetRequest || value == kAsioResyncRequest || value == kAsioLatenciesChanged ||
		       value == kAsioSupportsTimeInfo || value == kAsioOverload;
	case kAsioEngineVersion: return 2;
	case kAsioResetRequest:
		// Its settings were changed (in its control panel, mostly): it wants to be opened anew.
		{
			std::lock_guard lock(text_mutex_);
			reset_words_ = "the ASIO® driver asked to be opened again (its settings were changed?)";
		}
		reset_asked_ = true;
		SetEvent((HANDLE)wake_);
		return 1;
	case kAsioResyncRequest: return 1;
	case kAsioLatenciesChanged:
		latencies_changed_ = true;
		return 1;
	case kAsioSupportsTimeInfo: return 1;
	case kAsioOverload: return 1;
	default: return 0;
	}
}

void AsioOutput::fill_idle(uint8_t* out, size_t frames) {
	const size_t bytes = frames * stride_;
	if (transport_ == Transport::NativeDsd) {
		std::memset(out, 0x69, bytes);   // DSD silence
		return;
	}
	if (transport_ == Transport::Dop) {
		// DSD silence in both data bytes of every word; the marker is stamped afterwards.
		for (size_t i = 0; i < bytes; i += 4) {
			out[i] = 0;
			out[i + 1] = 0x69;
			out[i + 2] = 0x69;
			out[i + 3] = 0;
		}
		return;
	}
	std::memset(out, 0, bytes);   // zero as an integer and as a float
}

void AsioOutput::stamp_markers(uint8_t* out, size_t frames) {
	for (size_t f = 0; f < frames; ++f, ++dop_frames_) {
		const uint8_t marker = (dop_frames_ & 1) ? 0xFA : 0x05;
		for (uint32_t c = 0; c < fmt_.channels; ++c) out[(f * fmt_.channels + c) * 4 + 3] = marker;
	}
}

void AsioOutput::finish_discard() {
	rpos_.store(discard_to_.load());   // where the ring stood when the jump was asked for
	// What the driver still holds is the old place, faded: not audio of the new one.
	idle_run_ = latency_frames_.load() + buffer_frames_;
	primed_ = false;
	cut_ = Cut::None;
	held_faded_ = false;
	place_seq_.fetch_add(1, std::memory_order_acq_rel);
	place_rpos_.store(rpos_.load(), std::memory_order_relaxed);
	place_pending_.store(0, std::memory_order_relaxed);
	place_us_.store(now_us(), std::memory_order_relaxed);
	place_seq_.fetch_add(1, std::memory_order_release);
	discard_req_ = false;
}

void AsioOutput::produce(uint8_t* out, size_t n) {
	const bool pcm = transport_ == Transport::Pcm;
	const auto audible = [&] { return pcm && primed_ && !held_.load() && lead_left_ == 0 && rpos_.load() < wpos_.load(); };
	size_t done = 0;
	while (done < n) {
		uint8_t* at = out + done * stride_;
		const size_t want = n - done;
		// Requests: a jump, a pause, the end of a pause.
		if (discard_req_.load() && cut_ != Cut::Discard) {
			if (audible() || cut_ == Cut::Pause) {
				if (cut_ == Cut::None) {
					volume_.fade_out();
					peeked_ = 0;
				}
				cut_ = Cut::Discard;
			} else {
				finish_discard();
			}
		}
		if (paused_.load() && !held_.load() && cut_ == Cut::None) {
			if (audible()) {
				volume_.fade_out();
				peeked_ = 0;
				cut_ = Cut::Pause;
			} else {
				held_ = true;
				held_faded_ = false;
				held_since_ = now_ms();
			}
		}
		if (!paused_.load() && held_.load()) {
			held_ = false;
			if (held_faded_) volume_.fade_in();
			held_faded_ = false;
		}
		size_t k = 0;
		bool audio = false;
		if (cut_ != Cut::None) {
			// The fade of a cut: the audio that would come next, fading out, without taking it.
			const uint64_t r = rpos_.load(std::memory_order_relaxed) + peeked_ * stride_, w = wpos_.load(std::memory_order_acquire);
			k = std::min<size_t>(want, r < w ? (size_t)((w - r) / stride_) : 0);
			k = std::min(k, fade_frames_ + 2 > peeked_ ? fade_frames_ + 2 - peeked_ : 0);
			if (k > 0 && !volume_.silent()) {
				const size_t bytes = k * stride_, pos = (size_t)(r % ring_.size()), first = std::min(bytes, ring_.size() - pos);
				std::memcpy(at, ring_.data() + pos, first);
				std::memcpy(at + first, ring_.data(), bytes - first);
				volume_.process(at, k);
				peeked_ += k;
				audio = true;
			} else {
				// Faded to silence (or nothing more to fade): the cut is done.
				if (cut_ == Cut::Discard) {
					finish_discard();
				} else {
					held_ = true;
					held_faded_ = true;
					held_since_ = now_ms();
					cut_ = Cut::None;
				}
				continue;
			}
		} else if (!held_.load() && lead_left_ > 0) {
			k = std::min(want, lead_left_);
			fill_idle(at, k);
			lead_left_ -= k;
		} else if (!held_.load()) {
			const uint64_t r = rpos_.load(std::memory_order_relaxed), w = wpos_.load(std::memory_order_acquire);
			if (!primed_ && ((size_t)(w - r) >= head_start_ || draining_.load())) primed_ = true;
			const size_t have = primed_ ? (size_t)((w - r) / stride_) : 0;
			k = std::min(want, have);
			if (k > 0) {
				const size_t bytes = k * stride_, pos = (size_t)(r % ring_.size()), first = std::min(bytes, ring_.size() - pos);
				std::memcpy(at, ring_.data() + pos, first);
				std::memcpy(at + first, ring_.data(), bytes - first);
				if (pcm) volume_.process(at, k);
				rpos_.store(r + bytes, std::memory_order_release);
				audio = true;
			} else {
				k = want;
				fill_idle(at, k);
				// No audio although the stream is in full flow: the computer was too busy.
				if (primed_ && started_.load() && !draining_.load()) starved_bytes_.fetch_add(k * stride_);
			}
		} else {
			k = want;
			fill_idle(at, k);
		}
		if (audio) idle_run_ = 0;
		else idle_run_ += k;
		done += k;
	}
	if (transport_ == Transport::Dop) stamp_markers(out, n);
}

void AsioOutput::on_buffer(long index) {
	const size_t n = buffer_frames_;
	if ((index != 0 && index != 1) || n == 0 || quit_.load()) return;
	last_call_ms_.store(now_ms(), std::memory_order_relaxed);
	running_ = true;
	produce(block_.data(), n);
	for (size_t c = 0; c < types_.size(); ++c)
		asio_put_channel(types_[c], block_.data() + c * sample_bytes_, stride_, ring_float_, n, (uint8_t*)buffers_[2 * c + (size_t)index]);
	if (post_output_) static_cast<IASIO*>(driver_object_)->outputReady();
	// What has not sounded yet at this switch: the buffer just filled sounds after the latency
	// the driver gives, which covers the half playing now. Silence of ours at its end is no audio.
	const int64_t pending = std::max<int64_t>(0, (int64_t)(latency_frames_.load(std::memory_order_relaxed) + n) - (int64_t)idle_run_);
	quiet_.store(pending == 0, std::memory_order_relaxed);
	place_seq_.fetch_add(1, std::memory_order_acq_rel);
	place_rpos_.store(rpos_.load(std::memory_order_relaxed), std::memory_order_relaxed);
	place_pending_.store(pending, std::memory_order_relaxed);
	place_us_.store(now_us(), std::memory_order_relaxed);
	place_seq_.fetch_add(1, std::memory_order_release);
	// The end: everything handed over has sounded, and the driver holds only silence of ours.
	if (draining_.load() && cut_ == Cut::None && rpos_.load() == wpos_.load() && pending == 0) drained_ = true;
	last_fed_ms_.store(now_ms(), std::memory_order_relaxed);
}

void AsioOutput::convert(const uint8_t* in, size_t bytes) {
	if (transport_ == Transport::NativeDsd) {
		scratch_.assign(in, in + bytes);   // canonical DSD is what the ring holds
		return;
	}
	if (transport_ == Transport::Dop) {
		scratch_.resize(bytes * 2);
		dop_packer_.pack(in, scratch_.data(), bytes);   // per sample: 0, newer byte, older byte, marker
		return;
	}
	const size_t samples = bytes / fmt_.frame_bytes() * fmt_.channels;
	scratch_.resize(samples * 4);
	uint8_t* out = scratch_.data();
	const auto put = [&](size_t i, uint32_t u) {
		out[i * 4] = (uint8_t)u;
		out[i * 4 + 1] = (uint8_t)(u >> 8);
		out[i * 4 + 2] = (uint8_t)(u >> 16);
		out[i * 4 + 3] = (uint8_t)(u >> 24);
	};
	if (ring_float_) {
		// A driver of floats: exact for anything of 24 bits or fewer.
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
				std::memcpy(&v, in + i * 4, 4);
			}
			uint32_t u;
			std::memcpy(&u, &v, 4);
			put(i, u);
		}
		return;
	}
	// 32-bit integers with the audio at the top.
	switch (fmt_.pcm) {
	case PcmFormat::S16:
		for (size_t i = 0; i < samples; ++i) {
			int16_t v;
			std::memcpy(&v, in + i * 2, 2);
			put(i, (uint32_t)(uint16_t)v << 16);
		}
		break;
	case PcmFormat::S32:
		for (size_t i = 0; i < samples; ++i) {
			int32_t v;
			std::memcpy(&v, in + i * 4, 4);
			put(i, (uint32_t)v);
		}
		break;
	case PcmFormat::F32:
		if (dither_) {
			doubles_.resize(samples);
			ints_.resize(samples);
			for (size_t i = 0; i < samples; ++i) {
				float v;
				std::memcpy(&v, in + i * 4, 4);
				doubles_[i] = v;
			}
			dither_->process(doubles_.data(), samples / fmt_.channels, ints_.data());
			const unsigned shift = 32 - dither_->bits();
			for (size_t i = 0; i < samples; ++i) put(i, (uint32_t)ints_[i] << shift);
		} else {
			for (size_t i = 0; i < samples; ++i) {
				float v;
				std::memcpy(&v, in + i * 4, 4);
				const double scaled = std::nearbyint((double)v * 2147483648.0);
				put(i, (uint32_t)(int32_t)std::clamp(scaled, -2147483648.0, 2147483647.0));
			}
		}
		break;
	case PcmFormat::F64: break;   // never given to an output: only between two of Arietta's own stages
	}
}

bool AsioOutput::push(const uint8_t* data, size_t bytes, const std::atomic<bool>& abort) {
	int64_t last_seen = last_fed_ms_.load();
	int stalled_rounds = 0;
	while (bytes > 0) {
		if (abort.load() || failed_.load()) return false;
		const uint64_t w = wpos_.load(std::memory_order_relaxed);
		const uint64_t r = rpos_.load(std::memory_order_acquire);
		const size_t filled = (size_t)(w - r);
		size_t space = filled >= fill_limit_ ? 0 : fill_limit_ - filled;
		space -= space % stride_;
		if (space == 0) {
			// Full, and the driver has taken nothing for eight seconds while it should: it hangs.
			const int64_t seen = last_fed_ms_.load();
			if (paused_ || seen != last_seen) {
				last_seen = seen;
				stalled_rounds = 0;
			} else if (++stalled_rounds > 1600) {
				fail("the ASIO® driver stopped taking audio (was the device unplugged or switched off?)");
				return false;
			}
			std::this_thread::sleep_for(std::chrono::milliseconds(5));
			continue;
		}
		const size_t n = std::min(space, bytes);
		const size_t at = (size_t)(w % ring_.size());
		const size_t first = std::min(n, ring_.size() - at);
		std::memcpy(ring_.data() + at, data, first);
		std::memcpy(ring_.data(), data + first, n - first);
		wpos_.store(w + n, std::memory_order_release);
		data += n;
		bytes -= n;
		started_ = true;
	}
	return true;
}

bool AsioOutput::write(const uint8_t* data, size_t bytes, const std::atomic<bool>& abort) {
	if (!thread_.joinable() || failed_) return false;
	draining_ = false;
	drained_ = false;
	carry_.insert(carry_.end(), data, data + bytes);
	const size_t whole = carry_.size() - carry_.size() % in_group_;
	if (whole == 0) return true;
	convert(carry_.data(), whole);
	carry_.erase(carry_.begin(), carry_.begin() + (ptrdiff_t)whole);
	return push(scratch_.data(), scratch_.size(), abort);
}

void AsioOutput::finish() {
	if (!thread_.joinable()) return;
	if (!carry_.empty() && transport_ == Transport::Dop) {
		// Complete the last frame with DSD silence, if there is room for it (a few microseconds).
		carry_.resize(carry_.size() + (in_group_ - carry_.size() % in_group_) % in_group_, 0x69);
		convert(carry_.data(), carry_.size());
		const uint64_t w = wpos_.load(), r = rpos_.load();
		if (ring_.size() - (size_t)(w - r) >= scratch_.size()) {
			const size_t at = (size_t)(w % ring_.size()), first = std::min(scratch_.size(), ring_.size() - at);
			std::memcpy(ring_.data() + at, scratch_.data(), first);
			std::memcpy(ring_.data(), scratch_.data() + first, scratch_.size() - first);
			wpos_.store(w + scratch_.size());
		}
	}
	carry_.clear();
	draining_ = true;
}

bool AsioOutput::finished() const { return !thread_.joinable() || failed_.load() || drained_.load(); }

void AsioOutput::discard() {
	carry_.clear();
	if (!thread_.joinable()) return;
	started_ = false;
	volume_.settle();
	discard_to_ = wpos_.load();
	discard_req_ = true;
	SetEvent((HANDLE)wake_);   // stopped during a pause, the driver's thread carries it out
	for (int i = 0; i < 100 && discard_req_.load() && !failed_.load(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(5));
	if (failed_.load() || discard_req_.load()) {
		// No callback to do it (failed, or a driver that does not call): the queue is emptied here.
		if (!running_.load() || failed_.load()) {
			rpos_.store(wpos_.load());
			place_seq_.fetch_add(1, std::memory_order_acq_rel);
			place_rpos_.store(rpos_.load(), std::memory_order_relaxed);
			place_pending_.store(0, std::memory_order_relaxed);
			place_seq_.fetch_add(1, std::memory_order_release);
			discard_req_ = false;
		}
	}
	volume_.fade_reset();   // what is written next starts at full level, unless begin_softly() follows
}

void AsioOutput::set_paused(bool paused) {
	if (!paused) volume_.settle();   // a volume set during the pause is there at once
	paused_ = paused;
	if (wake_) SetEvent((HANDLE)wake_);
}

bool AsioOutput::set_gain(double linear) {
	gain_ = linear;
	if (!thread_.joinable()) return true;   // it is there for the stream to come
	if (transport_ != Transport::Pcm) return linear == 1.0;
	volume_.set_gain(linear);
	return true;
}

void AsioOutput::begin_softly() {
	if (thread_.joinable() && transport_ == Transport::Pcm) volume_.fade_in();
}

uint64_t AsioOutput::played_bytes() const {
	// What the callback had handed over at its last call, less what had not sounded then, less
	// what has sounded since (at most a buffer: the next call comes then).
	uint64_t rpos = 0;
	int64_t pending = 0, at = 0;
	for (int tries = 0; tries < 100; ++tries) {
		const uint32_t before = place_seq_.load(std::memory_order_acquire);
		rpos = place_rpos_.load(std::memory_order_relaxed);
		pending = place_pending_.load(std::memory_order_relaxed);
		at = place_us_.load(std::memory_order_relaxed);
		std::atomic_thread_fence(std::memory_order_acquire);
		if (!(before & 1) && place_seq_.load(std::memory_order_relaxed) == before) break;
	}
	if (pending > 0 && at > 0 && !held_.load()) {
		const double since = (double)(now_us() - at) * 1e-6 * rate_;
		pending -= (int64_t)std::clamp(since, 0.0, (double)buffer_frames_);
		pending = std::max<int64_t>(pending, 0);
	}
	const uint64_t back = (uint64_t)pending * stride_;
	return given(back >= rpos ? 0 : rpos - back);
}

double AsioOutput::starved_seconds() const {
	const double per_second = (double)rate_ * (double)stride_;
	return per_second > 0 ? (double)starved_bytes_.load() / per_second : 0.0;
}

DeviceCaps AsioOutput::capabilities() const {
	if (have_caps_) return caps_;
	DeviceCaps caps;
	if (in_use(driver_)) {   // playing: what it said before, and asked again when it is not
		said_before(driver_, caps);
		return caps;
	}
	in_driver_thread([&] {
		Loaded loaded;
		std::string why;
		if (load(driver_, loaded, why)) caps = ask_caps(loaded.p, driver_);
	});
	caps.hardware = what_lies_behind(driver_).empty();
	if (caps.rates.empty()) return caps;   // busy or gone: asked again next time
	note_said(driver_, caps);
	caps_ = caps;
	have_caps_ = true;
	return caps_;
}

OutputPath AsioOutput::path() const {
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
	return describe_path(f, what_lies_behind(driver_).empty() ? "through its ASIO® driver: nothing of Windows' in between" : "through the ASIO® driver " + driver_);
}

}  // namespace arietta
