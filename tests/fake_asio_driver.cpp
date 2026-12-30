// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// A stand-in ASIO® driver for the tests (Windows only, or Wine): a COM library as every ASIO
// driver is, which the tests register as "Arietta's stand-in" and Arietta loads by that name.
// It runs a clock of its own (a thread that calls the host back for each half of its double
// buffer at the pace of its rate), writes what it is given to files, and misbehaves on request.
// ASIO is a registered trademark of Steinberg Media Technologies GmbH.
//
// What it does is read from the file ARIETTA_FAKE_ASIO names, a line a setting, at each init():
//   name NAME            what it calls itself
//   outputs N            its outputs (2)
//   type T               the sample type of its outputs in PCM: Int16LSB, Int24LSB, Int32LSB,
//                        Float32LSB, Float64LSB, Int32LSB16/18/20/24, Int16MSB, Int24MSB,
//                        Int32MSB, Float32MSB, Int32MSB24 (Int32LSB)
//   dsd T                its DSD mode and the type there: DSDMSB1, DSDLSB1 (none)
//   rates R,R,...        the PCM rates it takes (44100 to 192000)
//   refuse_set R,...     rates it says it takes and will not be set to
//   dsd_rates R,...      the DSD rates (2822400,5644800)
//   buffer N             frames a half (512); in DSD mode N bytes, 8 N of ASIO's samples
//   latency N            the output latency it says, in its samples (two halves)
//   pace X               its clock runs X times as fast as real time (1)
//   record PATH          what each output is given goes to PATH.0, PATH.1, ..., as it sounds
//   log PATH             what it is asked to do, a line each, and "fault: ..." for what a driver
//                        may refuse (a call from another thread than the one that made it)
//   reset_after_ms N     asks the host to open it again (kAsioResetRequest) N ms after it starts
//   silent_after_ms N    stops calling back N ms after it starts, as an unplugged device
//   rate_after_ms N R    says its rate changed to R (sampleRateDidChange) N ms after it starts
//   fail_init            init() fails, with words
//   no_time_info         calls bufferSwitch, never bufferSwitchTimeInfo
//   no_output_ready      outputReady() is not there
#include <windows.h>
#include <objbase.h>

#include "asiosys.h"
#include "asio.h"
#include "iasiodrv.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace {

// {3F2E2F77-DD7F-4FF0-BA7F-6563E036D3E7}
const CLSID kFakeClsid = {0x3F2E2F77, 0xDD7F, 0x4FF0, {0xBA, 0x7F, 0x65, 0x63, 0xE0, 0x36, 0xD3, 0xE7}};

std::atomic<long> g_objects{0};
// What it does once in a program, however often it is loaded: it asks to be opened again once,
// and says its rate changed once.
std::atomic<bool> g_reset_said{false}, g_rate_said{false};
std::wstring g_source;   // the settings they were done under (only ever touched in init())

struct TypeName {
	const char* name;
	ASIOSampleType type;
	unsigned bytes;
};
const TypeName kTypes[] = {
	{"Int16LSB", ASIOSTInt16LSB, 2}, {"Int24LSB", ASIOSTInt24LSB, 3}, {"Int32LSB", ASIOSTInt32LSB, 4},
	{"Float32LSB", ASIOSTFloat32LSB, 4}, {"Float64LSB", ASIOSTFloat64LSB, 8}, {"Int32LSB16", ASIOSTInt32LSB16, 4},
	{"Int32LSB18", ASIOSTInt32LSB18, 4}, {"Int32LSB20", ASIOSTInt32LSB20, 4}, {"Int32LSB24", ASIOSTInt32LSB24, 4},
	{"Int16MSB", ASIOSTInt16MSB, 2}, {"Int24MSB", ASIOSTInt24MSB, 3}, {"Int32MSB", ASIOSTInt32MSB, 4},
	{"Float32MSB", ASIOSTFloat32MSB, 4}, {"Int32MSB24", ASIOSTInt32MSB24, 4},
	{"DSDMSB1", ASIOSTDSDInt8MSB1, 1}, {"DSDLSB1", ASIOSTDSDInt8LSB1, 1},
};

unsigned bytes_of(ASIOSampleType t) {
	for (const TypeName& k : kTypes)
		if (k.type == t) return k.bytes;
	return 4;
}

struct Config {
	std::string name = "Arietta's stand-in";
	long outputs = 2;
	ASIOSampleType type = ASIOSTInt32LSB;
	ASIOSampleType dsd = -1;
	std::vector<double> rates{44100, 48000, 88200, 96000, 176400, 192000};
	std::vector<double> dsd_rates{2822400, 5644800};
	std::vector<double> refuse_set;
	long buffer = 512;
	long latency = -1;
	double pace = 1;
	std::string record, log;
	long reset_after_ms = -1, silent_after_ms = -1, rate_after_ms = -1;
	double rate_to = 0;
	bool fail_init = false, time_info = true, output_ready = true;
	std::wstring source;   // the file read
};

std::vector<double> numbers(const std::string& text) {
	std::vector<double> out;
	std::stringstream in(text);
	for (std::string part; std::getline(in, part, ',');)
		if (!part.empty()) out.push_back(std::strtod(part.c_str(), nullptr));
	return out;
}

Config read_config() {
	Config c;
	wchar_t path[1024];
	const DWORD n = GetEnvironmentVariableW(L"ARIETTA_FAKE_ASIO", path, 1024);
	if (n == 0 || n >= 1024) return c;
	c.source.assign(path, n);
	std::ifstream in(path);
	for (std::string line; std::getline(in, line);) {
		while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
		const size_t space = line.find(' ');
		const std::string key = line.substr(0, space), value = space == std::string::npos ? std::string() : line.substr(space + 1);
		if (key == "name") c.name = value;
		else if (key == "outputs") c.outputs = std::atol(value.c_str());
		else if (key == "type" || key == "dsd") {
			for (const TypeName& k : kTypes)
				if (value == k.name) (key == "type" ? c.type : c.dsd) = k.type;
		} else if (key == "rates") c.rates = numbers(value);
		else if (key == "dsd_rates") c.dsd_rates = numbers(value);
		else if (key == "refuse_set") c.refuse_set = numbers(value);
		else if (key == "buffer") c.buffer = std::atol(value.c_str());
		else if (key == "latency") c.latency = std::atol(value.c_str());
		else if (key == "pace") c.pace = std::strtod(value.c_str(), nullptr);
		else if (key == "record") c.record = value;
		else if (key == "log") c.log = value;
		else if (key == "reset_after_ms") c.reset_after_ms = std::atol(value.c_str());
		else if (key == "silent_after_ms") c.silent_after_ms = std::atol(value.c_str());
		else if (key == "rate_after_ms") {
			std::stringstream v(value);
			v >> c.rate_after_ms >> c.rate_to;
		} else if (key == "fail_init") c.fail_init = true;
		else if (key == "no_time_info") c.time_info = false;
		else if (key == "no_output_ready") c.output_ready = false;
	}
	return c;
}

class FakeAsio final : public IASIO {
public:
	FakeAsio() : maker_(GetCurrentThreadId()) { ++g_objects; }

	HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override {
		if (!out) return E_POINTER;
		if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, kFakeClsid)) {
			*out = static_cast<IASIO*>(this);
			AddRef();
			return S_OK;
		}
		*out = nullptr;
		return E_NOINTERFACE;
	}
	ULONG STDMETHODCALLTYPE AddRef() override { return (ULONG)++refs_; }
	ULONG STDMETHODCALLTYPE Release() override {
		const long left = --refs_;
		if (left == 0) {
			same_thread("Release");
			if (running_) {
				note("fault: released while it runs");
				stop_clock();
			}
			if (!buffers_.empty()) note("fault: released with its buffers");
			note("released");
			close_records();
			delete this;
			--g_objects;
		}
		return (ULONG)left;
	}

	ASIOBool init(void*) override {
		config_ = read_config();
		if (config_.source != g_source) {   // another test: what it does once, it does again
			g_source = config_.source;
			g_reset_said = false;
			g_rate_said = false;
		}
		note("init");
		if (config_.fail_init) {
			error_ = "the stand-in was told to fail";
			return ASIOFalse;
		}
		rate_ = config_.rates.empty() ? 44100 : config_.rates.front();
		return ASIOTrue;
	}
	void getDriverName(char* name) override {
		std::strncpy(name, config_.name.c_str(), kASIODriverNameLength - 1);
		name[kASIODriverNameLength - 1] = '\0';
	}
	ASIOInt32 getDriverVersion() override { return 1; }
	void getErrorMessage(char* text) override {
		std::strncpy(text, error_.c_str(), kASIOErrorMessageLength - 1);
		text[kASIOErrorMessageLength - 1] = '\0';
	}

	ASIOError start() override {
		same_thread("start");
		if (buffers_.empty() || !callbacks_) return ASE_InvalidMode;
		if (running_) return ASE_OK;
		note("start");
		record_half(1);   // the second half sounds first: the host filled it before the start
		running_ = true;
		clock_ = std::thread([this] { run_clock(); });
		return ASE_OK;
	}
	ASIOError stop() override {
		same_thread("stop");
		note("stop");
		stop_clock();
		return ASE_OK;
	}

	ASIOError getChannels(ASIOInt32* ins, ASIOInt32* outs) override {
		*ins = 0;
		*outs = config_.outputs;
		return ASE_OK;
	}
	ASIOError getLatencies(ASIOInt32* in, ASIOInt32* out) override {
		*in = 0;
		*out = config_.latency >= 0 ? config_.latency : 2 * samples();
		return ASE_OK;
	}
	ASIOError getBufferSize(ASIOInt32* least, ASIOInt32* most, ASIOInt32* preferred, ASIOInt32* step) override {
		*least = *most = *preferred = samples();
		*step = 0;
		return ASE_OK;
	}
	ASIOError canSampleRate(ASIOSampleRate rate) override {
		for (double r : dsd_ ? config_.dsd_rates : config_.rates)
			if (r == rate) return ASE_OK;
		return ASE_NoClock;
	}
	ASIOError getSampleRate(ASIOSampleRate* rate) override {
		*rate = rate_;
		return ASE_OK;
	}
	ASIOError setSampleRate(ASIOSampleRate rate) override {
		same_thread("setSampleRate");
		if (canSampleRate(rate) != ASE_OK) return ASE_NoClock;
		if (std::find(config_.refuse_set.begin(), config_.refuse_set.end(), rate) != config_.refuse_set.end()) return ASE_NoClock;
		rate_ = rate;
		note("rate " + std::to_string((long long)rate));
		return ASE_OK;
	}
	ASIOError getClockSources(ASIOClockSource* clocks, ASIOInt32* count) override {
		if (*count < 1) return ASE_InvalidParameter;
		clocks[0] = ASIOClockSource{};
		clocks[0].index = 0;
		clocks[0].associatedChannel = -1;
		clocks[0].associatedGroup = -1;
		clocks[0].isCurrentSource = ASIOTrue;
		std::strcpy(clocks[0].name, "Internal");
		*count = 1;
		return ASE_OK;
	}
	ASIOError setClockSource(ASIOInt32) override { return ASE_OK; }
	ASIOError getSamplePosition(ASIOSamples* position, ASIOTimeStamp* stamp) override {
		const uint64_t p = position_.load();
		position->hi = (ASIOUInt32)(p >> 32);
		position->lo = (ASIOUInt32)p;
		const uint64_t ns = (uint64_t)std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
		stamp->hi = (ASIOUInt32)(ns >> 32);
		stamp->lo = (ASIOUInt32)ns;
		return ASE_OK;
	}
	ASIOError getChannelInfo(ASIOChannelInfo* info) override {
		if (info->isInput || info->channel < 0 || info->channel >= config_.outputs) return ASE_InvalidParameter;
		info->isActive = buffers_.empty() ? ASIOFalse : ASIOTrue;
		info->channelGroup = 0;
		info->type = dsd_ ? config_.dsd : config_.type;
		std::snprintf(info->name, kASIOChannelInfoNameLength, "Out %ld", (long)info->channel + 1);
		return ASE_OK;
	}
	ASIOError createBuffers(ASIOBufferInfo* infos, ASIOInt32 count, ASIOInt32 size, ASIOCallbacks* callbacks) override {
		same_thread("createBuffers");
		if (!buffers_.empty()) return ASE_InvalidMode;
		if (size != samples()) return ASE_InvalidParameter;
		callbacks_ = callbacks;
		const size_t bytes = (size_t)frames() * bytes_of(type());
		for (ASIOInt32 i = 0; i < count; ++i) {
			if (infos[i].isInput || infos[i].channelNum < 0 || infos[i].channelNum >= config_.outputs) return ASE_InvalidParameter;
			channels_.push_back(infos[i].channelNum);
			for (int half = 0; half < 2; ++half) {
				buffers_.emplace_back(bytes, 0xEE);   // not silence: what the host leaves unfilled shows
				infos[i].buffers[half] = buffers_.back().data();
			}
		}
		with_time_ = config_.time_info && callbacks->asioMessage(kAsioSelectorSupported, kAsioSupportsTimeInfo, nullptr, nullptr) == 1 &&
		             callbacks->asioMessage(kAsioSupportsTimeInfo, 0, nullptr, nullptr) == 1;
		note("buffers " + std::to_string((long)count) + " of " + std::to_string((long)size) + (with_time_ ? " with time info" : ""));
		if (!config_.record.empty())
			for (ASIOInt32 i = 0; i < count; ++i) records_.push_back(std::fopen((config_.record + "." + std::to_string(channels_[(size_t)i])).c_str(), "ab"));
		return ASE_OK;
	}
	ASIOError disposeBuffers() override {
		same_thread("disposeBuffers");
		if (running_) {
			note("fault: buffers disposed of while it runs");
			stop_clock();
		}
		buffers_.clear();
		channels_.clear();
		callbacks_ = nullptr;
		close_records();
		note("disposed");
		return ASE_OK;
	}
	ASIOError controlPanel() override { return ASE_NotPresent; }
	ASIOError future(ASIOInt32 selector, void* opt) override {
		ASIOIoFormat* io = static_cast<ASIOIoFormat*>(opt);
		switch (selector) {
		case kAsioCanDoIoFormat:
			if (io->FormatType == kASIOPCMFormat) return ASE_SUCCESS;
			return io->FormatType == kASIODSDFormat && config_.dsd != -1 ? ASE_SUCCESS : ASE_NotPresent;
		case kAsioSetIoFormat: {
			same_thread("future(kAsioSetIoFormat)");
			const bool dsd = io->FormatType == kASIODSDFormat;
			if (dsd && config_.dsd == -1) {
				io->FormatType = kASIOFormatInvalid;
				return ASE_NotPresent;
			}
			if (!buffers_.empty()) return ASE_InvalidMode;
			if (dsd != dsd_) {
				dsd_ = dsd;
				const std::vector<double>& list = dsd ? config_.dsd_rates : config_.rates;
				rate_ = list.empty() ? 0 : list.front();
				note(dsd ? "mode DSD" : "mode PCM");
			}
			return ASE_SUCCESS;
		}
		case kAsioGetIoFormat:
			io->FormatType = dsd_ ? kASIODSDFormat : kASIOPCMFormat;
			return ASE_SUCCESS;
		case kAsioCanTimeInfo: return ASE_SUCCESS;
		default: return ASE_NotPresent;
		}
	}
	ASIOError outputReady() override {
		if (!config_.output_ready) return ASE_NotPresent;
		ready_.fetch_add(1);
		return ASE_OK;
	}

private:
	ASIOSampleType type() const { return dsd_ ? config_.dsd : config_.type; }
	ASIOInt32 samples() const { return dsd_ ? config_.buffer * 8 : config_.buffer; }
	ASIOInt32 frames() const { return config_.buffer; }

	void note(const std::string& line) {
		if (config_.log.empty()) return;
		std::lock_guard lock(log_mutex_);
		if (FILE* f = std::fopen(config_.log.c_str(), "a")) {
			std::fprintf(f, "%s\n", line.c_str());
			std::fclose(f);
		}
	}
	void same_thread(const char* call) {
		if (GetCurrentThreadId() != maker_) note(std::string("fault: ") + call + " from another thread than the one that made the driver");
	}
	void record_half(int half) {
		for (size_t i = 0; i < records_.size(); ++i)
			if (records_[i]) std::fwrite(buffers_[2 * i + (size_t)half].data(), 1, buffers_[2 * i + (size_t)half].size(), records_[i]);
	}
	void close_records() {
		for (FILE* f : records_)
			if (f) std::fclose(f);
		records_.clear();
	}
	void stop_clock() {
		running_ = false;
		if (clock_.joinable()) clock_.join();
	}

	void run_clock() {
		using clock = std::chrono::steady_clock;
		const double period = (double)samples() / rate_ / std::max(config_.pace, 0.01);
		const auto begun = clock::now();
		auto next = begun;
		int index = 0;
		while (running_) {
			const long ms = (long)std::chrono::duration_cast<std::chrono::milliseconds>(clock::now() - begun).count();
			if (config_.reset_after_ms >= 0 && ms >= config_.reset_after_ms && !g_reset_said.exchange(true)) {
				note("asks to be opened again");
				callbacks_->asioMessage(kAsioResetRequest, 0, nullptr, nullptr);
			}
			if (config_.rate_after_ms >= 0 && ms >= config_.rate_after_ms && !g_rate_said.exchange(true)) {
				note("says its rate changed");
				callbacks_->sampleRateDidChange(config_.rate_to);
			}
			if (config_.silent_after_ms >= 0 && ms >= config_.silent_after_ms) {
				std::this_thread::sleep_for(std::chrono::milliseconds(5));
				continue;
			}
			if (with_time_) {
				ASIOTime t{};
				t.timeInfo.speed = 1.0;
				t.timeInfo.sampleRate = rate_;
				const uint64_t p = position_.load();
				t.timeInfo.samplePosition.hi = (ASIOUInt32)(p >> 32);
				t.timeInfo.samplePosition.lo = (ASIOUInt32)p;
				t.timeInfo.flags = kSystemTimeValid | kSamplePositionValid | kSampleRateValid;
				callbacks_->bufferSwitchTimeInfo(&t, index, ASIOTrue);
			} else {
				callbacks_->bufferSwitch(index, ASIOTrue);
			}
			record_half(index);
			position_.fetch_add((uint64_t)samples());
			index ^= 1;
			next += std::chrono::duration_cast<clock::duration>(std::chrono::duration<double>(period));
			std::this_thread::sleep_until(next);
		}
	}

	std::atomic<long> refs_{1};
	const DWORD maker_;
	Config config_;
	std::string error_;
	bool dsd_ = false;
	double rate_ = 44100;
	ASIOCallbacks* callbacks_ = nullptr;
	std::vector<std::vector<uint8_t>> buffers_;   // [2 * i + half] for the i-th channel made
	std::vector<ASIOInt32> channels_;
	std::vector<FILE*> records_;
	bool with_time_ = false;
	std::atomic<bool> running_{false};
	std::thread clock_;
	std::atomic<uint64_t> position_{0};
	std::atomic<long> ready_{0};
	std::mutex log_mutex_;
};

class Factory final : public IClassFactory {
public:
	HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override {
		if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_IClassFactory)) {
			*out = static_cast<IClassFactory*>(this);
			return S_OK;
		}
		*out = nullptr;
		return E_NOINTERFACE;
	}
	ULONG STDMETHODCALLTYPE AddRef() override { return 2; }
	ULONG STDMETHODCALLTYPE Release() override { return 1; }
	HRESULT STDMETHODCALLTYPE CreateInstance(IUnknown* outer, REFIID riid, void** out) override {
		if (outer) return CLASS_E_NOAGGREGATION;
		FakeAsio* driver = new FakeAsio;
		const HRESULT hr = driver->QueryInterface(riid, out);
		driver->Release();
		return hr;
	}
	HRESULT STDMETHODCALLTYPE LockServer(BOOL) override { return S_OK; }
};

Factory g_factory;

}  // namespace

extern "C" HRESULT __stdcall DllGetClassObject(REFCLSID clsid, REFIID riid, void** out) {
	if (!IsEqualCLSID(clsid, kFakeClsid)) return CLASS_E_CLASSNOTAVAILABLE;
	return g_factory.QueryInterface(riid, out);
}

extern "C" HRESULT __stdcall DllCanUnloadNow() { return S_FALSE; }
