// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The ASIO® output (asio_output.h). Its sample types on every system; on Windows (and Wine) the
// output itself against a stand-in driver the tests register (tests/fake_asio_driver.cpp): every
// sample in every type, native DSD both ways round, DSD over PCM, a rate it does not take, a
// driver that asks to be opened again or falls silent, pause and jumps, the volume, and that the
// driver is only ever spoken to from the thread that loaded it. ASIO is a registered trademark of
// Steinberg Media Technologies GmbH.
#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

#include "engine/asio_samples.h"

#ifdef _WIN32
#include <windows.h>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <mutex>
#include <thread>

#include "engine/asio_output.h"
#include "engine/output_report.h"
#include "engine/player.h"
#include "engine/system_audio.h"
#include "test_files.h"
#include "resampled_pcm.h"
#endif

using namespace arietta;

namespace {

std::vector<uint8_t> s32_ring(const std::vector<int32_t>& samples) {
	std::vector<uint8_t> out;
	for (int32_t v : samples)
		for (int b = 0; b < 4; ++b) out.push_back(uint8_t(uint32_t(v) >> (8 * b)));
	return out;
}

int64_t read_int(const uint8_t* p, unsigned bytes, bool big) {
	uint64_t u = 0;
	for (unsigned i = 0; i < bytes; ++i) u |= uint64_t(p[big ? bytes - 1 - i : i]) << (8 * i);
	const unsigned bits = 8 * bytes;
	if (bits < 64 && (u >> (bits - 1) & 1)) u |= ~uint64_t(0) << bits;   // the sign (eight bytes have theirs already; a shift by 64 is none)
	return int64_t(u);
}

}  // namespace

TEST(AsioSamples, EveryTypeIsKnownByItsNumber) {
	const AsioSample all[] = {AsioSample::Int16LSB, AsioSample::Int24LSB, AsioSample::Int32LSB, AsioSample::Float32LSB, AsioSample::Float64LSB,
	                          AsioSample::Int32LSB16, AsioSample::Int32LSB18, AsioSample::Int32LSB20, AsioSample::Int32LSB24, AsioSample::Int16MSB,
	                          AsioSample::Int24MSB, AsioSample::Int32MSB, AsioSample::Float32MSB, AsioSample::Float64MSB, AsioSample::Int32MSB16,
	                          AsioSample::Int32MSB18, AsioSample::Int32MSB20, AsioSample::Int32MSB24, AsioSample::DsdMSB1, AsioSample::DsdLSB1};
	for (AsioSample s : all) {
		EXPECT_EQ(asio_sample_of(asio_type_of(s)), s) << asio_sample_name(s);
		EXPECT_GT(asio_sample_bytes(s), 0u) << asio_sample_name(s);
	}
	// The numbers are the SDK's (asio.h), which drivers send.
	EXPECT_EQ(asio_sample_of(16), AsioSample::Int16LSB);
	EXPECT_EQ(asio_sample_of(17), AsioSample::Int24LSB);
	EXPECT_EQ(asio_sample_of(18), AsioSample::Int32LSB);
	EXPECT_EQ(asio_sample_of(19), AsioSample::Float32LSB);
	EXPECT_EQ(asio_sample_of(27), AsioSample::Int32LSB24);
	EXPECT_EQ(asio_sample_of(1), AsioSample::Int24MSB);
	EXPECT_EQ(asio_sample_of(33), AsioSample::DsdMSB1);
	EXPECT_EQ(asio_sample_of(32), AsioSample::DsdLSB1);
	EXPECT_EQ(asio_sample_of(40), AsioSample::Unknown);   // DSD in eight bits of their own: not written
	EXPECT_EQ(asio_sample_of(12345), AsioSample::Unknown);
	EXPECT_EQ(asio_sample_bits(AsioSample::Int24LSB), 24u);
	EXPECT_EQ(asio_sample_bits(AsioSample::Int32LSB20), 20u);
	EXPECT_EQ(asio_sample_bits(AsioSample::Float32LSB), 0u);
	EXPECT_TRUE(asio_sample_float(AsioSample::Float64MSB));
	EXPECT_TRUE(asio_sample_dsd(AsioSample::DsdLSB1));
	EXPECT_FALSE(asio_sample_dsd(AsioSample::Int32LSB));
}

// Each integer type gets the top bits of the ring's samples, as many as it carries, in its own
// order and place; float types the same values exactly.
TEST(AsioSamples, EachTypeGetsTheSamplesAsTheyAre) {
	// Two channels, the second the negative of the first, values of 16 bits at the top of 32,
	// and of 24 bits at the top of 32.
	std::vector<int32_t> s16, s24, s32;
	for (int32_t n : {1, -1, 32767, -32768, 1234, -4321, 0, 77}) {
		s16.push_back(n << 16);
		s16.push_back(-n << 16 == INT32_MIN ? INT32_MIN : (-n) << 16);
	}
	for (int32_t n : {1, -1, 8388607, -8388608, 123456, -654321, 0, 77}) {
		s24.push_back(n * 256);
		s24.push_back(n == -8388608 ? INT32_MIN : -n * 256);
	}
	for (int32_t n : {1, -1, INT32_MAX, INT32_MIN, 123456789, -987654321, 0, 77}) {
		s32.push_back(n);
		s32.push_back(n == INT32_MIN ? INT32_MAX : -n);
	}
	struct Case {
		AsioSample type;
		const std::vector<int32_t>* ring;
		unsigned bits;   // of the audio, which the type carries whole
	};
	const Case cases[] = {
		{AsioSample::Int16LSB, &s16, 16}, {AsioSample::Int16MSB, &s16, 16}, {AsioSample::Int24LSB, &s24, 24}, {AsioSample::Int24MSB, &s24, 24},
		{AsioSample::Int32LSB, &s32, 32}, {AsioSample::Int32MSB, &s32, 32}, {AsioSample::Int32LSB16, &s16, 16}, {AsioSample::Int32MSB16, &s16, 16},
		{AsioSample::Int32LSB24, &s24, 24}, {AsioSample::Int32MSB24, &s24, 24}, {AsioSample::Int32LSB20, &s16, 16},
		{AsioSample::Float32LSB, &s24, 24}, {AsioSample::Float32MSB, &s24, 24}, {AsioSample::Float64LSB, &s32, 32}, {AsioSample::Float64MSB, &s32, 32},
	};
	for (const Case& c : cases) {
		const std::vector<uint8_t> ring = s32_ring(*c.ring);
		const size_t frames = c.ring->size() / 2;
		const unsigned bytes = asio_sample_bytes(c.type);
		const bool big = std::string(asio_sample_name(c.type)).find("BE") != std::string::npos;
		for (size_t ch = 0; ch < 2; ++ch) {
			std::vector<uint8_t> out(frames * bytes, 0xEE);
			asio_put_channel(c.type, ring.data() + ch * 4, 8, false, frames, out.data());
			for (size_t f = 0; f < frames; ++f) {
				const int32_t want = (*c.ring)[f * 2 + ch];
				const uint8_t* at = out.data() + f * bytes;
				double got;   // as a fraction of full scale
				if (asio_sample_float(c.type)) {
					if (bytes == 4) {
						uint32_t u = uint32_t(read_int(at, 4, big));
						float v;
						std::memcpy(&v, &u, 4);
						got = v;
					} else {
						uint64_t u = uint64_t(read_int(at, 8, big));
						double v;
						std::memcpy(&v, &u, 8);
						got = v;
					}
				} else {
					const unsigned carried = asio_sample_bits(c.type);
					const int64_t v = read_int(at, bytes, big);
					// A low-aligned type keeps its sign through the bits above its own.
					got = double(v) / std::ldexp(1.0, int(carried) - 1);
				}
				EXPECT_EQ(got, double(want) / 2147483648.0) << asio_sample_name(c.type) << " channel " << ch << " frame " << f;
			}
		}
	}
}

// A ring of floats goes to a float driver bit for bit.
TEST(AsioSamples, FloatsToAFloatDriverAsTheyAre) {
	const float values[] = {0.5f, -0.25f, 1e-30f, -0.999999f, 0.0f, 0.1234567f};
	std::vector<uint8_t> ring(sizeof values);
	std::memcpy(ring.data(), values, sizeof values);
	std::vector<uint8_t> out(sizeof values);
	asio_put_channel(AsioSample::Float32LSB, ring.data(), 4, true, 6, out.data());
	EXPECT_EQ(out, ring);
	asio_put_channel(AsioSample::Float32MSB, ring.data(), 4, true, 6, out.data());
	for (size_t i = 0; i < 6; ++i)
		for (size_t b = 0; b < 4; ++b) EXPECT_EQ(out[i * 4 + b], ring[i * 4 + 3 - b]);
}

// DSD: a byte of eight samples a frame, the first at the top as the ring holds it, or turned
// round for a driver that wants the first at the bottom.
TEST(AsioSamples, DsdBothWaysRound) {
	const std::vector<uint8_t> ring = {0x80, 0x01, 0x69, 0x96, 0xF0, 0x0F, 0x12, 0x34};   // two channels
	std::vector<uint8_t> top(4), bottom(4);
	asio_put_channel(AsioSample::DsdMSB1, ring.data() + 1, 2, false, 4, top.data());
	asio_put_channel(AsioSample::DsdLSB1, ring.data() + 1, 2, false, 4, bottom.data());
	EXPECT_EQ(top, (std::vector<uint8_t>{0x01, 0x96, 0x0F, 0x34}));
	EXPECT_EQ(bottom, (std::vector<uint8_t>{0x80, 0x69, 0xF0, 0x2C}));
}

#ifdef _WIN32

namespace {

const wchar_t* const kClsid = L"{3F2E2F77-DD7F-4FF0-BA7F-6563E036D3E7}";
const std::string kName = "Arietta's stand-in";

std::wstring wide(const std::string& s) {
	std::wstring out(s.size() * 2 + 1, L'\0');
	out.resize((size_t)MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), out.data(), (int)out.size()));
	return out;
}

bool set_text(HKEY root, const std::wstring& path, const wchar_t* name, const std::wstring& value) {
	HKEY key = nullptr;
	if (RegCreateKeyExW(root, path.c_str(), 0, nullptr, 0, KEY_WRITE, nullptr, &key, nullptr) != ERROR_SUCCESS) return false;
	const LONG r = RegSetValueExW(key, name, 0, REG_SZ, (const BYTE*)value.c_str(), DWORD((value.size() + 1) * sizeof(wchar_t)));
	RegCloseKey(key);
	return r == ERROR_SUCCESS;
}

// The stand-in driver registered as ASIO drivers are (HKLM\SOFTWARE\ASIO\<name> and its COM
// class), told what to be by a file of its own, and taken away again.
struct FakeAsio {
	std::filesystem::path dir;
	std::string record, log;
	bool registered = false;

	explicit FakeAsio(const std::string& test, const std::string& settings = "") : dir(test_files::temp_dir() / ("asio-" + test)) {
		std::filesystem::remove_all(dir);
		std::filesystem::create_directories(dir);
		record = (dir / "played").generic_string();
		log = (dir / "log.txt").generic_string();
		std::ofstream((dir / "settings.txt").generic_string()) << "name " << kName << "\nrecord " << record << "\nlog " << log << "\n" << settings << "\n";
		SetEnvironmentVariableW(L"ARIETTA_FAKE_ASIO", wide((dir / "settings.txt").generic_string()).c_str());
		wchar_t self[MAX_PATH];
		const DWORD n = GetModuleFileNameW(nullptr, self, MAX_PATH);
		const std::wstring library = (std::filesystem::path(std::wstring(self, n)).parent_path() / L"fake_asio_driver.dll").wstring();
		const std::wstring cls = std::wstring(L"SOFTWARE\\Classes\\CLSID\\") + kClsid + L"\\InprocServer32";
		registered = std::filesystem::exists(library) && set_text(HKEY_LOCAL_MACHINE, cls, nullptr, library) &&
		             set_text(HKEY_LOCAL_MACHINE, cls, L"ThreadingModel", L"Apartment") &&
		             set_text(HKEY_LOCAL_MACHINE, L"SOFTWARE\\ASIO\\" + wide(kName), L"CLSID", kClsid) &&
		             set_text(HKEY_LOCAL_MACHINE, L"SOFTWARE\\ASIO\\" + wide(kName), L"Description", wide(kName));
	}
	~FakeAsio() {
		RegDeleteTreeW(HKEY_LOCAL_MACHINE, (L"SOFTWARE\\ASIO\\" + wide(kName)).c_str());
		RegDeleteTreeW(HKEY_LOCAL_MACHINE, (std::wstring(L"SOFTWARE\\Classes\\CLSID\\") + kClsid).c_str());
		SetEnvironmentVariableW(L"ARIETTA_FAKE_ASIO", nullptr);
	}

	test_files::Bytes played(int channel) const {
		std::ifstream f(record + "." + std::to_string(channel), std::ios::binary);
		return test_files::Bytes(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
	}
	std::string said() const {
		std::ifstream f(log);
		return std::string(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
	}
	// What a driver may take amiss: a call from another thread, buffers left behind.
	std::vector<std::string> faults() const {
		std::vector<std::string> out;
		std::ifstream f(log);
		for (std::string line; std::getline(f, line);)
			if (line.rfind("fault:", 0) == 0) out.push_back(line);
		return out;
	}
	size_t count(const std::string& line) const {
		size_t n = 0;
		std::ifstream f(log);
		for (std::string l; std::getline(f, l);) n += l == line;
		return n;
	}
};

#define NEEDS_THE_STAND_IN(fake) \
	if (!(fake).registered) GTEST_SKIP() << "the stand-in ASIO driver could not be registered (it needs HKLM: Wine, or an administrator)"

OutputOptions plain() {
	OutputOptions o;
	o.lead_in = 0;
	return o;
}

struct Played {
	std::vector<std::string> errors, notices;
	bool ended = false;
};

// A file played through the Player to the stand-in driver; `during` is called on the way.
Played play(const std::string& file, double limit, const OutputOptions& options = plain(), std::function<void(Player&)> during = {},
            double volume_db = 0) {
	Played p;
	std::mutex m;
	std::string why;
	std::unique_ptr<Output> out = open_output(Route::Asio, kName, options, &why);
	if (!out) {
		p.errors.push_back(why);
		return p;
	}
	Player player(std::move(out));
	PlayerEvents events;
	events.on_error = [&](const std::string& e) {
		std::lock_guard lock(m);
		p.errors.push_back(e);
	};
	events.on_notice = [&](const std::string& n) {
		std::lock_guard lock(m);
		p.notices.push_back(n);
	};
	player.set_events(events);
	if (volume_db != 0) player.set_volume_db(volume_db);
	std::atomic<bool> done{false};
	std::thread t([&] {
		player.run({TrackRef{file}});
		done = true;
	});
	if (during) during(player);
	const auto start = std::chrono::steady_clock::now();
	while (!done && std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count() < limit) std::this_thread::sleep_for(std::chrono::milliseconds(20));
	p.ended = done;
	if (!done) player.stop();
	t.join();
	return p;
}

// A WAV whose left channel counts 1, 2, 3 ... and whose right counts -1, -2, -3 ..., each
// times `step` (so that low bits are at work too), in `bits` bits.
std::string counting_wav(const std::string& name, uint32_t rate, unsigned bits, size_t frames, int64_t step = 1) {
	test_files::Bytes bytes;
	for (size_t i = 1; i <= frames; ++i)
		for (int64_t v : {int64_t(i) * step, -int64_t(i) * step})
			for (unsigned b = 0; b < bits / 8; ++b) bytes.push_back(uint8_t(uint64_t(v) >> (8 * b)));
	return test_files::write_file(name, test_files::wav(2, rate, bits, bytes));
}

// What a channel was given in the stand-in's type, as numbers at `scale` (2^(bits-1) of the
// audio); a value that is no whole number there is counted as `inexact`.
std::vector<int64_t> values_of(const test_files::Bytes& got, AsioSample type, double scale, size_t* inexact) {
	std::vector<int64_t> out;
	const unsigned bytes = asio_sample_bytes(type);
	const bool big = std::string(asio_sample_name(type)).find("BE") != std::string::npos;
	for (size_t i = 0; i + bytes <= got.size(); i += bytes) {
		double v;
		if (asio_sample_float(type)) {
			if (bytes == 4) {
				uint32_t u = uint32_t(read_int(&got[i], 4, big));
				float f;
				std::memcpy(&f, &u, 4);
				v = f;
			} else {
				uint64_t u = uint64_t(read_int(&got[i], 8, big));
				std::memcpy(&v, &u, 8);
			}
		} else {
			v = double(read_int(&got[i], bytes, big)) / std::ldexp(1.0, int(asio_sample_bits(type)) - 1);
		}
		const double at = v * scale;
		if (at != std::round(at)) ++*inexact;
		out.push_back(std::llround(at));
	}
	return out;
}

struct Stretch {
	int64_t first, last;
};

// The stretches of counting in what a channel got (a hundred values at least; zeros between).
std::vector<Stretch> stretches_of(const std::vector<int64_t>& v, int64_t sign, size_t* strange) {
	std::vector<Stretch> out;
	*strange = 0;
	for (size_t i = 0; i < v.size(); ++i) {
		const int64_t x = v[i] * sign;
		if (x == 0) continue;
		if (!out.empty() && x == out.back().last + 1) out.back().last = x;
		else if (i + 1 < v.size() && v[i + 1] * sign == x + 1) out.push_back({x, x});
		else ++*strange;
	}
	std::vector<Stretch> kept;
	for (const Stretch& s : out)
		if (s.last - s.first + 1 >= 100) kept.push_back(s);
		else *strange += size_t(s.last - s.first + 1);
	return kept;
}

// Whether the frames before the one that holds `first` hold the counting from `from` to it,
// faded in: each no more than its own value and none of it out of order, the fade rising to the
// stretch (a fade is 15 ms, so at most 720 frames at 48 kHz).
bool fades_into(const std::vector<int64_t>& v, int64_t first, int64_t from) {
	const auto at = std::find(v.begin(), v.end(), first);
	if (at == v.end() || first - from > 720 || first < from) return false;
	const size_t i = size_t(at - v.begin());
	if (i < size_t(first - from)) return false;
	double last_ratio = 1.0;
	for (int64_t n = first - 1; n >= from; --n) {
		const int64_t got = v[i - size_t(first - n)];
		if (got < 0 || got > n) return false;
		const double ratio = double(got) / double(n);
		if (ratio > last_ratio + 1e-3) return false;   // going back in time, the fade only falls
		last_ratio = ratio;
	}
	return first == from || double(v[i - 1]) >= 0.95 * double(first - 1);
}

std::string seen(const std::vector<Stretch>& parts) {
	std::string out;
	for (const Stretch& s : parts) out += std::to_string(s.first) + ".." + std::to_string(s.last) + " ";
	return out;
}

}  // namespace

// The driver is listed by its name, asked what it takes when it is opened (and listed with that
// from then on), and reported on without being switched to DSD or set to another rate.
TEST(Asio, TheDriverIsListedAskedAndReportedOn) {
	FakeAsio fake("listed", "dsd DSDMSB1\nrates 44100,48000,96000\ndsd_rates 2822400,5644800");
	NEEDS_THE_STAND_IN(fake);
	std::string why;
	bool found = false;
	for (const DeviceCaps& d : list_outputs(Route::Asio, &why)) found = found || d.id == kName;
	EXPECT_TRUE(found) << why;
	EXPECT_EQ(fake.count("init"), 0u) << "listing loaded the driver";
	std::unique_ptr<Output> out = open_output(Route::Asio, kName, plain(), &why);
	ASSERT_TRUE(out) << why;
	const DeviceCaps caps = out->capabilities();
	EXPECT_EQ(caps.rates, (std::vector<uint32_t>{44100, 48000, 96000}));
	EXPECT_EQ(caps.dsd_rates, (std::vector<uint32_t>{2822400, 5644800}));
	EXPECT_EQ(caps.channels, 2u);
	// Listed again by its name, it says what it said it takes, without being loaded for that
	// (the app's list said nothing of DSD for a driver it had played DSD through).
	const size_t loaded = fake.count("init");
	bool said_listed = false;
	for (const DeviceCaps& d : list_outputs(Route::Asio, &why))
		if (d.id == kName) {
			said_listed = true;
			EXPECT_EQ(d.rates, (std::vector<uint32_t>{44100, 48000, 96000}));
			EXPECT_EQ(d.dsd_rates, (std::vector<uint32_t>{2822400, 5644800}));
		}
	EXPECT_TRUE(said_listed) << why;
	EXPECT_EQ(fake.count("init"), loaded) << "listing loaded the driver";
	const std::string report = output_details(Route::Asio, kName);
	EXPECT_NE(report.find(kName), std::string::npos) << report;
	EXPECT_NE(report.find("S32_LE"), std::string::npos) << report;
	EXPECT_EQ(fake.faults(), std::vector<std::string>{});
	const std::string said = fake.said();
	const size_t report_at = said.rfind("init");
	EXPECT_EQ(said.find("rate ", report_at), std::string::npos) << "the report set a rate:\n" << said;
	EXPECT_EQ(said.find("mode DSD", report_at), std::string::npos) << "the report switched the driver to DSD:\n" << said;
}

// Every sample of a file, in each type a driver may want, and nothing else in the counting.
TEST(Asio, EverySampleInEachTypeADriverWants) {
	struct Case {
		const char* type;
		AsioSample sample;
		unsigned bits;   // of the file
		int64_t step;
	};
	const Case cases[] = {
		{"Int32LSB", AsioSample::Int32LSB, 24, 1}, {"Int24LSB", AsioSample::Int24LSB, 24, 1},   {"Int16LSB", AsioSample::Int16LSB, 16, 1},
		{"Int32LSB24", AsioSample::Int32LSB24, 24, 1}, {"Int24MSB", AsioSample::Int24MSB, 24, 1}, {"Float32LSB", AsioSample::Float32LSB, 24, 1},
		{"Float64LSB", AsioSample::Float64LSB, 32, 257}, {"Int32LSB", AsioSample::Int32LSB, 32, 257}, {"Float32LSB", AsioSample::Float32LSB, 16, 1},
	};
	for (const Case& c : cases) {
		SCOPED_TRACE(std::string(c.type) + " from " + std::to_string(c.bits) + " bits");
		FakeAsio fake(std::string("types-") + c.type + "-" + std::to_string(c.bits), std::string("type ") + c.type + "\npace 4");
		NEEDS_THE_STAND_IN(fake);
		const size_t frames = 24000;
		const std::string file = counting_wav(std::string("asio-") + c.type + std::to_string(c.bits) + ".wav", 48000, c.bits, frames, c.step);
		const Played p = play(file, 20);
		ASSERT_TRUE(p.ended);
		EXPECT_TRUE(p.errors.empty()) << p.errors[0];
		for (int ch = 0; ch < 2; ++ch) {
			size_t inexact = 0, strange = 0;
			std::vector<int64_t> v = values_of(fake.played(ch), c.sample, std::ldexp(1.0, int(c.bits) - 1), &inexact);
			for (int64_t& x : v) {
				if (x % c.step != 0) ++inexact;
				x /= c.step;
			}
			EXPECT_EQ(inexact, 0u) << "channel " << ch;
			const std::vector<Stretch> parts = stretches_of(v, ch == 0 ? 1 : -1, &strange);
			ASSERT_EQ(parts.size(), 1u) << seen(parts);
			EXPECT_EQ(parts[0].first, 1);
			EXPECT_EQ(parts[0].last, int64_t(frames));
			EXPECT_EQ(strange, 0u) << "channel " << ch;
		}
		EXPECT_EQ(fake.faults(), std::vector<std::string>{});
		EXPECT_EQ(fake.count("rate 48000"), 1u) << fake.said();
	}
}

namespace {

test_files::Bytes dsd_bytes(size_t per_channel) {
	test_files::Bytes dsd;
	for (size_t i = 0; i < per_channel; ++i) {
		dsd.push_back(uint8_t(i * 7 + 1));
		dsd.push_back(uint8_t(i * 13 + 5));
	}
	return dsd;
}

uint8_t turned(uint8_t b) {
	uint8_t r = 0;
	for (int i = 0; i < 8; ++i) r = uint8_t(r | ((b >> i) & 1) << (7 - i));
	return r;
}

}  // namespace

// Native DSD to a driver that takes it, with the first bit at the top and at the bottom of each
// byte: every byte arrives.
TEST(Asio, NativeDsdBothWaysRound) {
	for (const char* kind : {"DSDMSB1", "DSDLSB1"}) {
		SCOPED_TRACE(kind);
		FakeAsio fake(std::string("dsd-") + kind, std::string("dsd ") + kind + "\npace 4");
		NEEDS_THE_STAND_IN(fake);
		const size_t per_channel = 2822400 / 8 / 2;   // half a second of DSD64
		const test_files::Bytes dsd = dsd_bytes(per_channel);
		const std::string file = test_files::write_file(std::string("asio-") + kind + ".dff", test_files::dsdiff_plain(2, dsd));
		const Played p = play(file, 20);
		ASSERT_TRUE(p.ended);
		EXPECT_TRUE(p.errors.empty()) << p.errors[0];
		// Asked what it takes, then opened in DSD mode: its buffers are of DSD's samples.
		const std::string said = fake.said();
		EXPECT_NE(said.find("mode DSD\nbuffers 2 of 4096"), std::string::npos) << said;
		for (int ch = 0; ch < 2; ++ch) {
			test_files::Bytes want;
			for (size_t i = 0; i < per_channel; ++i) want.push_back(std::string(kind) == "DSDLSB1" ? turned(dsd[i * 2 + size_t(ch)]) : dsd[i * 2 + size_t(ch)]);
			const test_files::Bytes got = fake.played(ch);
			const auto at = std::search(got.begin(), got.end(), want.begin(), want.end());
			EXPECT_NE(at, got.end()) << "channel " << ch << ": the DSD did not arrive as it was";
		}
		EXPECT_EQ(fake.faults(), std::vector<std::string>{});
	}
}

// DSD over PCM to a driver that takes no DSD, where the listener says the DAC understands it:
// every DSD byte in the words, under the markers in turn.
TEST(Asio, DsdOverPcm) {
	FakeAsio fake("dop", "type Int32LSB\npace 4");
	NEEDS_THE_STAND_IN(fake);
	const size_t per_channel = 2822400 / 8 / 2;
	const test_files::Bytes dsd = dsd_bytes(per_channel);
	const std::string file = test_files::write_file("asio-dop.dff", test_files::dsdiff_plain(2, dsd));
	OutputOptions o = plain();
	o.allow_dop = true;
	const Played p = play(file, 20, o);
	ASSERT_TRUE(p.ended);
	EXPECT_TRUE(p.errors.empty()) << p.errors[0];
	EXPECT_EQ(fake.count("rate 176400"), 1u) << fake.said();
	for (int ch = 0; ch < 2; ++ch) {
		const test_files::Bytes got = fake.played(ch);
		test_files::Bytes bytes, markers;
		for (size_t i = 0; i + 4 <= got.size(); i += 4) {
			markers.push_back(got[i + 3]);
			bytes.push_back(got[i + 2]);
			bytes.push_back(got[i + 1]);
			EXPECT_EQ(got[i], 0) << "the lowest byte of a DoP word is empty";
		}
		for (size_t i = 0; i + 1 < markers.size(); ++i)
			if (markers[i] != 0) {
				EXPECT_TRUE((markers[i] == 0x05 && markers[i + 1] == 0xFA) || (markers[i] == 0xFA && markers[i + 1] == 0x05)) << "at word " << i;
			}
		test_files::Bytes want;
		for (size_t i = 0; i < per_channel; ++i) want.push_back(dsd[i * 2 + size_t(ch)]);
		EXPECT_NE(std::search(bytes.begin(), bytes.end(), want.begin(), want.end()), bytes.end()) << "channel " << ch;
	}
	EXPECT_EQ(fake.faults(), std::vector<std::string>{});
}

// A driver that takes neither DSD nor DoP (none asked for): the player makes the DSD into PCM.
TEST(Asio, DsdToADriverThatTakesNoneIsMadeIntoPcm) {
	FakeAsio fake("no-dsd", "type Int32LSB\npace 4");
	NEEDS_THE_STAND_IN(fake);
	const std::string file = test_files::write_file("asio-no-dsd.dff", test_files::dsdiff_plain(2, dsd_bytes(2822400 / 8 / 4)));
	const Played p = play(file, 20);
	ASSERT_TRUE(p.ended);
	EXPECT_TRUE(p.errors.empty()) << p.errors[0];
	EXPECT_EQ(fake.count("mode DSD"), 0u) << fake.said();
	EXPECT_EQ(fake.count("rate 176400"), 1u) << fake.said();   // DSD64 made into PCM at a 16th of its rate
}

// A rate the driver does not take: played at one it does, by Arietta's resampler.
TEST(Asio, ResamplingToS32KeepsTheLowBits) {
	FakeAsio fake("precision", "type Int32LSB\nrates 96000\npace 4");
	NEEDS_THE_STAND_IN(fake);
	const test_files::ResampledPcm tone;
	const Played p = play(test_files::write_file("precision.wav", tone.wav), 20);
	ASSERT_TRUE(p.ended);
	ASSERT_TRUE(p.errors.empty()) << p.errors.front();
	ASSERT_EQ(tone.left.size(), 24000u);
	for (int ch = 0; ch < 2; ++ch) {
		size_t inexact = 0;
		const auto got = values_of(fake.played(ch), AsioSample::Int32LSB, 2147483648.0, &inexact);
		// The driver may clock silence before the first block arrives.
		auto it = std::find_if(got.begin(), got.end(), [](auto v) { return v != 0; });
		ASSERT_GE(size_t(got.end() - it), tone.left.size());
		for (size_t i = 0; i < tone.left.size(); ++i)
			ASSERT_EQ(it[i], ch ? -tone.left[i] : tone.left[i]) << i;
	}
}

TEST(Asio, VolumePrecedesClippingOfResampledPeaks) {
	FakeAsio fake("headroom", "type Int32LSB\nrates 48000\npace 4");
	NEEDS_THE_STAND_IN(fake);
	const auto file = test_files::write_file("peaks.wav", test_files::intersample_peaks());
	const Played p = play(file, 20, plain(), {}, -6);
	ASSERT_TRUE(p.ended);
	ASSERT_TRUE(p.errors.empty()) << p.errors.front();
	const double peak = std::sqrt(2.0) * (32767.0 / 32768) * std::pow(10.0, -6.0 / 20);
	for (int ch = 0; ch < 2; ++ch) {
		size_t inexact = 0;
		const auto got = values_of(fake.played(ch), AsioSample::Int32LSB, 2147483648.0, &inexact);
		auto it = std::find_if(got.begin(), got.end(), [](auto v) { return v != 0; });
		ASSERT_GE(size_t(got.end() - it), 12000u);
		EXPECT_NEAR(it[9601] / 2147483648.0, peak, 0.001);
		EXPECT_NEAR(it[9605] / 2147483648.0, -peak, 0.001);
	}
}

TEST(Asio, ARateTheDriverDoesNotTakeIsResampled) {
	FakeAsio fake("rate", "rates 44100,48000\npace 4");
	NEEDS_THE_STAND_IN(fake);
	const std::string file = counting_wav("asio-96k.wav", 96000, 24, 48000);
	const Played p = play(file, 20);
	ASSERT_TRUE(p.ended);
	EXPECT_TRUE(p.errors.empty()) << p.errors[0];
	EXPECT_EQ(fake.count("rate 96000"), 0u) << fake.said();
	EXPECT_EQ(fake.count("rate 48000"), 1u) << fake.said();
}

// A rate the driver says it takes and will not be set to: the music is resampled to one it takes, and not left unplayed.
TEST(Asio, ARateTheDriverWillNotBeSetToIsResampled) {
	FakeAsio fake("rate-set", "rates 48000,44100\nrefuse_set 44100\npace 4");
	NEEDS_THE_STAND_IN(fake);
	const Played p = play(counting_wav("asio-44k-refused.wav", 44100, 24, 44100), 20);
	ASSERT_TRUE(p.ended);
	EXPECT_TRUE(p.errors.empty()) << p.errors[0];
	EXPECT_EQ(fake.count("rate 44100"), 0u) << fake.said();
	EXPECT_EQ(fake.count("start"), 1u) << fake.said();           // at 48 kHz, where it is
}

// A driver that asks to be opened again (its settings changed in its own panel): it is, and the
// music goes on where it was heard, nothing of it lost.
TEST(Asio, ADriverThatAsksToBeOpenedAgain) {
	FakeAsio fake("reset", "reset_after_ms 400");
	NEEDS_THE_STAND_IN(fake);
	const size_t frames = 48000 * 3 / 2;
	const Played p = play(counting_wav("asio-reset.wav", 48000, 24, frames), 20);
	ASSERT_TRUE(p.ended);
	EXPECT_TRUE(p.errors.empty()) << p.errors[0];
	EXPECT_EQ(fake.count("asks to be opened again"), 1u) << fake.said();
	EXPECT_EQ(fake.count("start"), 2u) << fake.said();   // the stream, and the stream opened again
	size_t inexact = 0, strange = 0;
	const std::vector<Stretch> parts = stretches_of(values_of(fake.played(0), AsioSample::Int32LSB, 8388608.0, &inexact), 1, &strange);
	ASSERT_FALSE(parts.empty());
	EXPECT_EQ(parts.front().first, 1) << seen(parts);
	EXPECT_EQ(parts.back().last, int64_t(frames)) << seen(parts);
	for (size_t i = 0; i + 1 < parts.size(); ++i) EXPECT_LE(parts[i + 1].first, parts[i].last + 1) << "frames lost: " << seen(parts);
	EXPECT_EQ(fake.faults(), std::vector<std::string>{});
}

TEST(Asio, AClockChangeReopensWithTheReportedReason) {
	for (int rate : {44100, 0, 48000}) {
		SCOPED_TRACE(rate);
		FakeAsio fake("clock-" + std::to_string(rate), "rate_after_ms 200 " + std::to_string(rate));
		NEEDS_THE_STAND_IN(fake);
		const Played p = play(counting_wav("asio-clock.wav", 48000, 24, 48000), 10);
		ASSERT_TRUE(p.ended);
		ASSERT_TRUE(p.errors.empty()) << p.errors.front();
		EXPECT_EQ(fake.count("says its rate changed"), 1u) << fake.said();
		EXPECT_EQ(fake.count("start"), rate == 48000 ? 1u : 2u) << fake.said();
		if (rate != 48000) {
			const auto reason = rate ? "now runs at 44.1 kHz" : "lost its clock";
			EXPECT_EQ(std::count_if(p.notices.begin(), p.notices.end(), [&](const auto& n) { return n.find(reason) != std::string::npos; }), 1);
		}
	}
}

// A driver that stops calling back (its device unplugged): the output fails within seconds,
// with words, and does not hang.
TEST(Asio, ADriverThatFallsSilent) {
	FakeAsio fake("silent", "silent_after_ms 300");
	NEEDS_THE_STAND_IN(fake);
	const auto start = std::chrono::steady_clock::now();
	const Played p = play(counting_wav("asio-silent.wav", 48000, 24, 48000 * 4), 15);
	const double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
	ASSERT_TRUE(p.ended);
	ASSERT_FALSE(p.errors.empty());
	EXPECT_NE(p.errors[0].find(kName), std::string::npos) << p.errors[0];
	EXPECT_LT(took, 8.0);
	EXPECT_EQ(fake.faults(), std::vector<std::string>{});
}

// A pause long enough for the driver to be stopped, and a jump: nothing of the music lost at
// the pause, the jump lands where asked.
TEST(Asio, PauseAndJumpLoseNothing) {
	FakeAsio fake("pause", "");
	NEEDS_THE_STAND_IN(fake);
	const size_t frames = 48000 * 3;
	const Played p = play(counting_wav("asio-pause.wav", 48000, 24, frames), 25, plain(), [](Player& player) {
		std::this_thread::sleep_for(std::chrono::milliseconds(600));
		player.set_paused(true);
		std::this_thread::sleep_for(std::chrono::milliseconds(900));
		player.set_paused(false);
		std::this_thread::sleep_for(std::chrono::milliseconds(500));
		player.seek_to(2.0);
	});
	ASSERT_TRUE(p.ended);
	EXPECT_TRUE(p.errors.empty()) << p.errors[0];
	EXPECT_GE(fake.count("stop"), 2u) << "the driver was not stopped during the pause:\n" << fake.said();
	size_t inexact = 0, strange = 0;
	const std::vector<int64_t> v = values_of(fake.played(0), AsioSample::Int32LSB, 8388608.0, &inexact);
	const std::vector<Stretch> parts = stretches_of(v, 1, &strange);
	ASSERT_EQ(parts.size(), 3u) << seen(parts);   // before the pause, after it, after the jump
	EXPECT_EQ(parts[0].first, 1) << seen(parts);
	// After the pause the music goes on where it faded out, fading in: the frames before the
	// second stretch are the counting that is not in it, faded, and none is lost.
	EXPECT_TRUE(fades_into(v, parts[1].first, parts[0].last + 1)) << seen(parts);
	// The jump lands on 2 s, also behind a fade.
	EXPECT_TRUE(fades_into(v, parts[2].first, 96001)) << seen(parts);
	EXPECT_EQ(parts[2].last, int64_t(frames)) << seen(parts);
	EXPECT_EQ(fake.faults(), std::vector<std::string>{});
}

// The volume in the samples, as on every output: half the level is half of every sample.
TEST(Asio, TheVolumeIsInTheSamples) {
	FakeAsio fake("volume", "type Float32LSB\npace 4");
	NEEDS_THE_STAND_IN(fake);
	const size_t frames = 24000;
	const Played p = play(counting_wav("asio-volume.wav", 48000, 24, frames, 64), 20, plain(), {}, 20 * std::log10(0.5));
	ASSERT_TRUE(p.ended);
	EXPECT_TRUE(p.errors.empty()) << p.errors[0];
	// A float driver carries 24 bits (a float's mantissa), so the volume stage dithers to them
	// while it is at work: each sample is its half within a step or two.
	size_t inexact = 0;
	const std::vector<int64_t> v = values_of(fake.played(0), AsioSample::Float32LSB, 8388608.0, &inexact);
	const auto start = std::find_if(v.begin(), v.end(), [](int64_t x) { return x != 0; });
	ASSERT_NE(start, v.end());
	ASSERT_GE(size_t(v.end() - start), frames);
	size_t off = 0;
	for (size_t n = 1; n <= frames; ++n)
		if (std::llabs(start[ptrdiff_t(n - 1)] - int64_t(n) * 32) > 2) ++off;
	EXPECT_EQ(off, 0u) << "samples not halved";
}

// A player can append another track after finish(), on the same stream.
// Wait for each end, then check exactly what reached the driver's left channel.
TEST(Asio, MoreAudioAfterFinish) {
	FakeAsio fake("more", "type Int32LSB");
	NEEDS_THE_STAND_IN(fake);
	AudioFormat f;
	f.kind = SampleKind::PCM;
	f.rate = 48000;
	f.channels = 2;
	f.pcm = PcmFormat::S32;
	f.bits = 24;
	std::string why;
	auto out = open_output(Route::Asio, kName, plain(), &why);
	ASSERT_TRUE(out && out->open(f, &why)) << why;
	const std::atomic<bool> abort{false};
	for (int marker : {1, 2}) {
		const std::vector<int32_t> samples(12000 * 2, marker * 256);
		ASSERT_TRUE(out->write(reinterpret_cast<const uint8_t*>(samples.data()), samples.size() * sizeof(int32_t), abort));
		EXPECT_FALSE(out->finished());
		out->finish();
		for (int i = 0; i < 500 && !out->finished(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
		ASSERT_TRUE(out->finished());
		ASSERT_FALSE(out->failed()) << out->last_error();
	}
	out->close();
	size_t inexact = 0;
	auto got = values_of(fake.played(0), AsioSample::Int32LSB, 8388608.0, &inexact);
	got.erase(std::remove(got.begin(), got.end(), 0), got.end());
	ASSERT_EQ(got.size(), 24000u);
	EXPECT_EQ(inexact, 0u);
	EXPECT_EQ(std::count(got.begin(), got.begin() + 12000, 1), 12000);
	EXPECT_EQ(std::count(got.begin() + 12000, got.end(), 2), 12000);
}

// One driver at a time in a program, as ASIO has it: a second output is refused with words.
TEST(Asio, OneDriverAtATime) {
	FakeAsio fake("one", "");
	NEEDS_THE_STAND_IN(fake);
	AudioFormat f;
	f.kind = SampleKind::PCM;
	f.rate = 48000;
	f.channels = 2;
	f.pcm = PcmFormat::S32;
	f.bits = 24;
	std::string why;
	std::unique_ptr<Output> first = open_output(Route::Asio, kName, plain(), &why), second = open_output(Route::Asio, kName, plain(), &why);
	ASSERT_TRUE(first && second) << why;
	ASSERT_TRUE(first->open(f, &why)) << why;
	EXPECT_FALSE(second->open(f, &why));
	EXPECT_FALSE(why.empty());
	first->close();
	EXPECT_TRUE(second->open(f, &why)) << why;
	second->close();
	EXPECT_EQ(fake.faults(), std::vector<std::string>{});
}

// The path names the driver and calls a file played as it is bit-perfect.
TEST(Asio, ThePathNamesTheDriver) {
	FakeAsio fake("path", "type Int24LSB");
	NEEDS_THE_STAND_IN(fake);
	AudioFormat f;
	f.kind = SampleKind::PCM;
	f.rate = 44100;
	f.channels = 2;
	f.pcm = PcmFormat::S32;
	f.bits = 24;
	std::string why;
	std::unique_ptr<Output> out = open_output(Route::Asio, kName, plain(), &why);
	ASSERT_TRUE(out && out->open(f, &why)) << why;
	const OutputPath path = out->path();
	EXPECT_TRUE(path.exact) << path.text;
	EXPECT_NE(path.text.find("ASIO"), std::string::npos) << path.text;
	EXPECT_NE(path.text.find(kName), std::string::npos) << path.text;
	EXPECT_EQ(path.device_bits, 24u) << path.text;
	out->close();
}

#endif
