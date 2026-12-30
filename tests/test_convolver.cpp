// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// Long filters: the transform against the plain sum it stands for, the convolver against the
// plain sum of products, and correction filters read from the files measuring programs write.
#include <gtest/gtest.h>

#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <random>
#include <vector>

#include "engine/convolver.h"
#include "engine/correction.h"
#include "engine/eq.h"
#include "engine/fft.h"
#include "engine/processor.h"
#include "test_files.h"

using namespace arietta;

namespace {

constexpr double kPi = 3.14159265358979323846;

std::vector<double> noise(size_t count, unsigned seed, double scale = 1.0) {
	std::mt19937 rng(seed);
	std::uniform_real_distribution<double> d(-scale, scale);
	std::vector<double> v(count);
	for (double& x : v) x = d(rng);
	return v;
}

double largest_difference(const std::vector<double>& a, const std::vector<double>& b) {
	double most = 0;
	for (size_t i = 0; i < std::min(a.size(), b.size()); ++i) most = std::max(most, std::fabs(a[i] - b[i]));
	return most;
}

// One channel through a convolver, fed in pieces of the given sizes (again and again).
std::vector<double> through(Convolver& c, const std::vector<double>& signal, const std::vector<size_t>& pieces, bool finish = true) {
	std::vector<double> out;
	size_t at = 0, turn = 0;
	while (at < signal.size()) {
		const size_t n = std::min(pieces[turn++ % pieces.size()], signal.size() - at);
		c.process(signal.data() + at, n, out);
		at += n;
	}
	if (finish) c.finish(out);
	return out;
}

// The response of a few equaliser filters as points in time: a filter with a known curve.
std::vector<double> response_of(const EqProfile& profile, uint32_t rate, size_t points) {
	Equaliser eq(profile, rate, 1);
	std::vector<double> h(points, 0.0);
	h[0] = 1.0;
	eq.process(h.data(), points);
	// What the equaliser played lower by is not part of the curve.
	const double undo = std::pow(10.0, -eq.headroom_db() / 20.0);
	for (double& v : h) v *= undo;
	return h;
}

std::vector<float> as_float(const std::vector<double>& v) { return std::vector<float>(v.begin(), v.end()); }

std::string filter_file(const std::string& name, uint32_t rate, const std::vector<std::vector<double>>& channels) {
	size_t longest = 0;
	for (const auto& c : channels) longest = std::max(longest, c.size());
	std::vector<float> samples(longest * channels.size(), 0.0f);
	for (size_t c = 0; c < channels.size(); ++c)
		for (size_t i = 0; i < channels[c].size(); ++i) samples[i * channels.size() + c] = (float)channels[c][i];
	return test_files::write_file(name, test_files::wav_float((unsigned)channels.size(), rate, samples));
}

AudioFormat pcm(uint32_t rate, uint32_t channels, PcmFormat kind = PcmFormat::S16) {
	AudioFormat f;
	f.kind = SampleKind::PCM;
	f.rate = rate;
	f.channels = channels;
	f.pcm = kind;
	f.bits = kind == PcmFormat::S16 ? 16 : 32;
	return f;
}

}  // namespace

TEST(Fft, AgreesWithThePlainSum) {
	for (const size_t n : {size_t{4}, size_t{8}, size_t{64}, size_t{1024}}) {
		const std::vector<double> x = noise(n, (unsigned)n);
		RealFft fft(n);
		std::vector<double> spectrum(2 * fft.bins()), back(n);
		fft.forward(x.data(), spectrum.data());
		for (size_t k = 0; k <= n / 2; ++k) {
			long double re = 0, im = 0;
			for (size_t i = 0; i < n; ++i) {
				const long double a = 2 * (long double)kPi * (long double)k * (long double)i / (long double)n;
				re += x[i] * std::cos(a);
				im -= x[i] * std::sin(a);
			}
			ASSERT_NEAR(spectrum[2 * k], (double)re, 1e-10) << "length " << n << ", frequency " << k;
			ASSERT_NEAR(spectrum[2 * k + 1], (double)im, 1e-10) << "length " << n << ", frequency " << k;
		}
		fft.inverse(spectrum.data(), back.data());
		EXPECT_LT(largest_difference(x, back), 1e-13) << "length " << n;
	}
	// A long one, there and back.
	const std::vector<double> x = noise(1 << 17, 5);
	RealFft fft(x.size());
	std::vector<double> spectrum(2 * fft.bins()), back(x.size());
	fft.forward(x.data(), spectrum.data());
	fft.inverse(spectrum.data(), back.data());
	EXPECT_LT(largest_difference(x, back), 1e-12);
	EXPECT_THROW(RealFft(48), std::invalid_argument);
	EXPECT_EQ(RealFft::power_of_two_from(1000), 1024u);
	EXPECT_EQ(RealFft::power_of_two_from(1024), 1024u);
}

TEST(Convolver, GivesThePlainSumOfProducts) {
	const std::vector<double> signal = noise(20000, 1);
	unsigned seed = 10;
	for (const size_t points : {size_t{1}, size_t{7}, size_t{256}, size_t{300}, size_t{1000}, size_t{5000}}) {
		for (const size_t block : {size_t{0}, size_t{64}, size_t{1024}}) {
			for (const size_t delay : {size_t{0}, std::min<size_t>(points - 1, 100)}) {
				const std::vector<double> filter = noise(points, ++seed, 0.1);
				const auto plan = ConvolverPlan::make({filter}, delay, block);
				ASSERT_TRUE(plan);
				Convolver convolver(plan, 1);
				const std::vector<double> got = through(convolver, signal, {1, 4410, 17, 2205, 8192, 300});
				std::vector<double> plain;
				convolve_plainly(signal, filter, delay, plain);
				ASSERT_EQ(got.size(), signal.size()) << points << " points, block " << block << ", delay " << delay;
				EXPECT_LT(largest_difference(got, plain), 1e-12) << points << " points, block " << block << ", delay " << delay;
				EXPECT_EQ(convolver.held(), 0u);
			}
		}
	}
}

TEST(Convolver, HoldsBackOnlyWhatItMust) {
	const std::vector<double> filter = noise(3000, 3, 0.1);
	const auto plan = ConvolverPlan::make({filter}, 1500, 512);
	Convolver convolver(plan, 1);
	const std::vector<double> signal = noise(5000, 4);
	std::vector<double> out;
	convolver.process(signal.data(), 5000, out);
	// Nine whole blocks are done (4608 frames), of which the first 1500 are the filter's delay.
	EXPECT_EQ(out.size(), 4608u - 1500u);
	EXPECT_EQ(convolver.held(), 5000u - out.size());
	convolver.finish(out);
	EXPECT_EQ(out.size(), 5000u);
	// Fresh after the end: the same again gives the same again.
	const std::vector<double> again = through(convolver, signal, {5000});
	EXPECT_EQ(again, out);
	// And after a jump nothing of what was before is left in it.
	std::vector<double> scrap;
	convolver.process(signal.data(), 777, scrap);
	convolver.reset();
	EXPECT_EQ(through(convolver, signal, {123}), out);
}

TEST(Convolver, AFilterForEachChannelOrOneForAll) {
	const std::vector<double> left = noise(500, 7, 0.1), right = noise(900, 8, 0.1);
	const std::vector<double> a = noise(4000, 9), b = noise(4000, 10);
	std::vector<double> both(8000);
	for (size_t i = 0; i < 4000; ++i) {
		both[2 * i] = a[i];
		both[2 * i + 1] = b[i];
	}
	std::vector<double> want_a, want_b, out;
	{
		Convolver convolver(ConvolverPlan::make({left, right}, 0), 2);
		convolver.process(both.data(), 4000, out);
		convolver.finish(out);
		convolve_plainly(a, left, 0, want_a);
		convolve_plainly(b, right, 0, want_b);
		ASSERT_EQ(out.size(), 8000u);
		for (size_t i = 0; i < 4000; ++i) {
			ASSERT_NEAR(out[2 * i], want_a[i], 1e-12);
			ASSERT_NEAR(out[2 * i + 1], want_b[i], 1e-12);
		}
	}
	{
		out.clear();
		Convolver convolver(ConvolverPlan::make({left}, 0), 2);
		convolver.process(both.data(), 4000, out);
		convolver.finish(out);
		convolve_plainly(b, left, 0, want_b);
		for (size_t i = 0; i < 4000; ++i) {
			ASSERT_NEAR(out[2 * i], want_a[i], 1e-12);
			ASSERT_NEAR(out[2 * i + 1], want_b[i], 1e-12);
		}
	}
}

// Not a pass-or-fail matter on a busy machine, but it must be far from "too slow to play": a
// filter of three seconds on two channels at the highest rate DSD is converted to. Under an
// emulator (tools/distro_check.sh debian-13-arm64 sets ARIETTA_TEST_EMULATED) speed says nothing.
TEST(Convolver, KeepsUpWithTheHighestRates) {
	if (std::getenv("ARIETTA_TEST_EMULATED")) GTEST_SKIP() << "speed says nothing under an emulator";
	const uint32_t rate = 352800;
	const std::vector<double> filter = noise(rate * 3, 20, 1e-3);
	const auto plan = ConvolverPlan::make({filter}, 0);
	Convolver convolver(plan, 2);
	const std::vector<double> second = noise(rate * 2, 21);
	std::vector<double> out;
	const auto before = std::chrono::steady_clock::now();
	for (int s = 0; s < 4; ++s) convolver.process(second.data(), rate, out);
	const double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - before).count();
	RecordProperty("times_playing_speed", std::to_string(4.0 / took));
	std::printf("          %zu points in blocks of %zu at %.1f kHz, two channels: %.1f times playing speed\n", plan->points, plan->block, rate / 1000.0, 4.0 / took);
	EXPECT_LT(took, 4.0);
}

TEST(Correction, ReadsTheFilesMeasuringProgramsWrite) {
	const std::vector<double> one = noise(800, 30, 0.05), two = noise(600, 31, 0.05);
	{
		// One channel: the same filter for every channel.
		Correction c;
		std::string why;
		ASSERT_TRUE(read_correction({filter_file("Living room.wav", 44100, {one})}, c, &why)) << why;
		EXPECT_EQ(c.name, "Living room");
		ASSERT_EQ(c.sets.size(), 1u);
		EXPECT_EQ(c.sets[0].rate, 44100u);
		EXPECT_EQ(c.filters(), 1u);
		EXPECT_TRUE(c.fits(1));
		EXPECT_TRUE(c.fits(2));
		EXPECT_TRUE(c.fits(6));
		ASSERT_EQ(c.sets[0].responses[0].size(), one.size());
		for (size_t i = 0; i < one.size(); ++i) ASSERT_EQ(c.sets[0].responses[0][i], (double)(float)one[i]);
	}
	{
		// Two channels in one file: left and right.
		Correction c;
		ASSERT_TRUE(read_correction({filter_file("both.wav", 48000, {one, two})}, c));
		EXPECT_EQ(c.filters(), 2u);
		EXPECT_TRUE(c.fits(2));
		EXPECT_FALSE(c.fits(1));
		EXPECT_FALSE(c.fits(6));
		// The shorter one counts as followed by zeros.
		EXPECT_EQ(c.sets[0].responses[1].size(), one.size());
		EXPECT_EQ(c.sets[0].responses[1][700], 0.0);
	}
	{
		// A file per channel: the names say which is which, whatever order they are given in.
		for (const auto& names : std::vector<std::pair<std::string, std::string>>{{"study L.wav", "study R.wav"}, {"Filter_left.wav", "Filter_right.wav"}, {"a-right-ear.wav", "b-left-ear.wav"}, {"deskR.wav", "deskL.wav"}}) {
			const bool first_is_left = names.first.find("L.") != std::string::npos || names.first.find("left") != std::string::npos;
			const std::string f1 = filter_file(names.first, 44100, {first_is_left ? one : two});
			const std::string f2 = filter_file(names.second, 44100, {first_is_left ? two : one});
			for (const bool swapped : {false, true}) {
				Correction c;
				std::string why;
				ASSERT_TRUE(read_correction(swapped ? std::vector<std::string>{f2, f1} : std::vector<std::string>{f1, f2}, c, &why)) << why;
				ASSERT_EQ(c.filters(), 2u);
				EXPECT_EQ(c.sets[0].responses[0][5], (double)(float)one[5]) << names.first;
				EXPECT_EQ(c.sets[0].responses[1][5], (double)(float)two[5]) << names.first;
			}
		}
		Correction named;
		ASSERT_TRUE(read_correction({filter_file("study L.wav", 44100, {one}), filter_file("study R.wav", 44100, {two})}, named));
		EXPECT_EQ(named.name, "study");
	}
	{
		// The same filter made for several rates: a set for each, and the one made for a rate serves it.
		Correction c;
		std::string why;
		ASSERT_TRUE(read_correction({filter_file("room 48000.wav", 48000, {one, two}), filter_file("room 44100.wav", 44100, {two, one}), filter_file("room 96000.wav", 96000, {one, one})}, c, &why)) << why;
		ASSERT_EQ(c.sets.size(), 3u);
		EXPECT_EQ(c.sets[0].rate, 44100u);
		EXPECT_EQ(c.sets[2].rate, 96000u);
		EXPECT_EQ(c.set_for(48000)->rate, 48000u);
		EXPECT_EQ(c.set_for(88200)->rate, 96000u);          // none made for it: the nearest above
		EXPECT_EQ(c.set_for(192000)->rate, 96000u);         // none above: the highest
		EXPECT_EQ(c.set_for(22050)->rate, 44100u);
		EXPECT_EQ(c.name, "room");
	}
	{
		// The other ways of writing the numbers: whole numbers of 24 bits, and floats of 64.
		test_files::Bytes ints;
		const int32_t whole[3] = {4194304, -2097152, 12345};       // a half, minus a quarter, a small one
		for (const int32_t v : whole) test_files::put_le(ints, (uint64_t)(uint32_t)v & 0xffffff, 3);
		Correction c;
		std::string why;
		ASSERT_TRUE(read_correction({test_files::write_file("whole.wav", test_files::wav(1, 44100, 24, ints))}, c, &why)) << why;
		ASSERT_EQ(c.sets[0].responses[0].size(), 3u);
		EXPECT_EQ(c.sets[0].responses[0][0], 0.5);
		EXPECT_EQ(c.sets[0].responses[0][1], -0.25);
		EXPECT_EQ(c.sets[0].responses[0][2], 12345 / 8388608.0);
		test_files::Bytes wide;
		test_files::put_text(wide, "RIFF");
		test_files::put_le(wide, 36 + 3 * 8, 4);
		test_files::put_text(wide, "WAVEfmt ");
		test_files::put_le(wide, 16, 4);
		test_files::put_le(wide, 3, 2);
		test_files::put_le(wide, 1, 2);
		test_files::put_le(wide, 96000, 4);
		test_files::put_le(wide, 96000 * 8, 4);
		test_files::put_le(wide, 8, 2);
		test_files::put_le(wide, 64, 2);
		test_files::put_text(wide, "data");
		test_files::put_le(wide, 3 * 8, 4);
		for (const double v : {0.75, -0.125, 0.001}) {
			uint64_t bits;
			std::memcpy(&bits, &v, 8);
			test_files::put_le(wide, bits, 8);
		}
		Correction d;
		ASSERT_TRUE(read_correction({test_files::write_file("wide.wav", wide)}, d, &why)) << why;
		EXPECT_EQ(d.sets[0].rate, 96000u);
		ASSERT_EQ(d.sets[0].responses[0].size(), 3u);
		EXPECT_EQ(d.sets[0].responses[0][0], 0.75);
		EXPECT_EQ(d.sets[0].responses[0][1], -0.125);
		EXPECT_NEAR(d.sets[0].responses[0][2], 0.001, 1e-10);
	}
	{
		// What does not go together, or is no filter, is refused with the reason.
		Correction c;
		std::string why;
		EXPECT_FALSE(read_correction({filter_file("x1.wav", 44100, {one, two}), filter_file("x2.wav", 44100, {one, two})}, c, &why));
		EXPECT_NE(why.find("more than one channel"), std::string::npos) << why;
		EXPECT_FALSE(read_correction({filter_file("y1.wav", 44100, {one, two}), filter_file("y2.wav", 48000, {one})}, c, &why));
		EXPECT_NE(why.find("do not belong together"), std::string::npos) << why;
		EXPECT_FALSE(read_correction({filter_file("silent.wav", 44100, {std::vector<double>(100, 0.0)})}, c, &why));
		EXPECT_NE(why.find("only silence"), std::string::npos) << why;
		EXPECT_FALSE(read_correction({filter_file("song.wav", 8000, {std::vector<double>(8000 * 31, 0.1)})}, c, &why));
		EXPECT_NE(why.find("longer than thirty seconds"), std::string::npos) << why;
		EXPECT_FALSE(read_correction({(test_files::temp_dir() / "not there.wav").generic_string()}, c, &why));
		EXPECT_FALSE(why.empty());
		EXPECT_FALSE(read_correction({test_files::write_file("words.wav", {'n', 'o'})}, c, &why));
		EXPECT_FALSE(read_correction({}, c, &why));
	}
}

TEST(Correction, AFilterThatRaisesNothingIsPlayedAsItIs) {
	// A cut only: the curve never rises above the line.
	EqProfile cut;
	cut.bands.push_back({EqBand::Kind::Peak, 80, -8.0, 2.0});
	cut.bands.push_back({EqBand::Kind::HighShelf, 6000, -3.0, 0.7});
	const std::vector<double> h = response_of(cut, 44100, 6000);
	Correction c;
	ASSERT_TRUE(read_correction({filter_file("cut.wav", 44100, {h})}, c));
	const auto ready = c.ready(44100);
	ASSERT_TRUE(ready);
	EXPECT_EQ(ready->lowered_db, 0.0);
	EXPECT_EQ(ready->made_for, 44100u);
	EXPECT_EQ(ready->top_hz, 0.0);
	EXPECT_EQ(ready->plan->delay, 0u);
	EXPECT_EQ(c.ready(44100), ready);                     // made once
	// Through the stage: the sum of products with the numbers of the file, nothing else.
	std::vector<double> points(h.size());
	for (size_t i = 0; i < h.size(); ++i) points[i] = (double)(float)h[i];
	points.resize(ready->points);
	const std::vector<double> signal = noise(30000, 40, 0.5);
	std::vector<uint8_t> bytes(signal.size() * 2), out;
	std::vector<double> exact(signal.size());
	for (size_t i = 0; i < signal.size(); ++i) {
		const auto v = (int16_t)std::lrint(signal[i] * 32767);
		std::memcpy(bytes.data() + 2 * i, &v, 2);
		exact[i] = v / 32768.0;
	}
	auto stage = make_corrector(pcm(44100, 1), std::make_shared<Correction>());
	EXPECT_FALSE(stage);
	const auto shared = std::make_shared<Correction>();
	ASSERT_TRUE(read_correction({filter_file("cut.wav", 44100, {h})}, *shared));
	stage = make_corrector(pcm(44100, 1), shared);
	ASSERT_TRUE(stage);
	EXPECT_EQ(stage->output_format().pcm, PcmFormat::F32);
	stage->process(bytes.data(), 20000 * 2, out);
	EXPECT_EQ(stage->held_frames(), 20000 - out.size() / 4);
	stage->process(bytes.data() + 20000 * 2, 10000 * 2, out);
	stage->finish(out);
	ASSERT_EQ(out.size(), signal.size() * 4);
	std::vector<double> plain;
	convolve_plainly(exact, points, 0, plain);
	for (size_t i = 0; i < signal.size(); ++i) {
		float v;
		std::memcpy(&v, out.data() + 4 * i, 4);
		ASSERT_NEAR(v, plain[i], 1e-7) << i;
	}
	EXPECT_EQ(stage->description(), "correction filter applied by Arietta (\"cut\", " + std::to_string(ready->points) + " points)");
	EXPECT_TRUE(stage->report().empty());
}

TEST(Correction, IsPlayedLowerByWhatItRaises) {
	EqProfile boost;
	boost.bands.push_back({EqBand::Kind::Peak, 60, 7.5, 1.5});
	boost.bands.push_back({EqBand::Kind::Peak, 3000, -4.0, 1.0});
	const std::vector<double> h = response_of(boost, 48000, 16000);
	const auto c = std::make_shared<Correction>();
	ASSERT_TRUE(read_correction({filter_file("Boosting.wav", 48000, {h})}, *c));
	const auto ready = c->ready(48000);
	ASSERT_TRUE(ready);
	EXPECT_NEAR(ready->lowered_db, -7.5, 0.02);
	// The curve as it is played: the filter's, lower by that much.
	for (const double hz : {30.0, 60.0, 200.0, 1000.0, 3000.0, 12000.0})
		EXPECT_NEAR(c->response_db(hz, 48000), boost.response_db(hz, 48000) + ready->lowered_db, 0.002) << hz;
	const auto stage = make_corrector(pcm(48000, 2), c);
	ASSERT_TRUE(stage);
	EXPECT_NE(stage->description().find("7.5 dB lower so that what it raises cannot clip"), std::string::npos) << stage->description();
	// Of two channels with different filters, both are lowered by what the higher one needs.
	const auto two = std::make_shared<Correction>();
	std::vector<double> quiet(h.size(), 0.0);
	quiet[0] = 0.5;
	ASSERT_TRUE(read_correction({filter_file("Two.wav", 48000, {h, quiet})}, *two));
	EXPECT_NEAR(two->ready(48000)->lowered_db, -7.5, 0.02);
	EXPECT_NEAR(two->response_db(1000, 48000, 1), 20 * std::log10(0.5) - 7.5, 0.02);
}

TEST(Correction, AFilterMadeForAnotherRateDoesTheSameAtThisOne) {
	EqProfile curve;
	curve.bands.push_back({EqBand::Kind::Peak, 45, -9.0, 3.0});
	curve.bands.push_back({EqBand::Kind::Peak, 120, -5.0, 2.0});
	curve.bands.push_back({EqBand::Kind::LowShelf, 300, -2.0, 0.7});
	curve.bands.push_back({EqBand::Kind::Peak, 2500, -3.0, 1.2});
	const uint32_t made_for = 48000;
	const std::vector<double> h = response_of(curve, made_for, 48000);
	const auto c = std::make_shared<Correction>();
	ASSERT_TRUE(read_correction({filter_file("Curve.wav", made_for, {h})}, *c));
	for (const uint32_t rate : {44100u, 88200u, 96000u, 192000u}) {
		const auto ready = c->ready(rate);
		ASSERT_TRUE(ready) << rate;
		EXPECT_EQ(ready->made_for, made_for);
		EXPECT_EQ(ready->lowered_db, 0.0) << rate;
		// What the filter does at the rate it was made for, it does at this one: the same curve.
		for (const double hz : {20.0, 45.0, 80.0, 120.0, 300.0, 1000.0, 2500.0, 8000.0, 15000.0, 19000.0})
			EXPECT_NEAR(c->response_db(hz, rate), curve.response_db(hz, made_for), 0.002) << hz << " Hz at " << rate;
		const auto stage = make_corrector(pcm(rate, 2), c);
		ASSERT_TRUE(stage);
		if (rate > made_for) {
			// It knows nothing of what lies above half its own rate, and lets nothing of it through.
			EXPECT_NEAR(ready->top_hz, 24000.0, 1.0);
			EXPECT_LT(c->response_db(26000, rate), -120.0);
			EXPECT_NE(stage->description().find("made for 48.0 kHz and brought to"), std::string::npos) << stage->description();
			EXPECT_NE(stage->description().find("so that nothing above 24.0 kHz comes through"), std::string::npos) << stage->description();
			EXPECT_EQ(ready->edge_hz, 0.0);
		} else {
			EXPECT_EQ(ready->top_hz, 0.0);
			EXPECT_EQ(stage->description().find("nothing above"), std::string::npos) << stage->description();
			// Brought down, it gets the edge of the filter that changed its rate, which lowers the
			// music's top (20 to 22.05 kHz at 44.1 kHz), and the path line says so.
			EXPECT_NEAR(ready->edge_hz, 20000.0, 50.0);
			EXPECT_LT(c->response_db(21500, rate), curve.response_db(21500, made_for) - 3.0);
			EXPECT_NE(stage->description().find("made for 48.0 kHz and brought to 44.1 kHz, which lowers what lies above 20.0 kHz"),
			          std::string::npos)
			    << stage->description();
		}
	}
}

TEST(Correction, TheFiltersOwnDelayIsTakenOut) {
	// A filter with a symmetric response (the kind that changes no timing between the notes): its
	// loudest point is in its middle, and without care everything would come that much later.
	const size_t half = 2000;
	std::vector<double> h(2 * half + 1);
	for (size_t i = 0; i < h.size(); ++i) {
		const double t = (double)i - (double)half;
		const double window = 0.5 + 0.5 * std::cos(kPi * t / (double)(half + 1));
		h[i] = (t == 0 ? 0.3 : 0.3 * std::sin(kPi * 0.3 * t) / (kPi * 0.3 * t)) * window;
	}
	// The right channel's filter comes three samples later (as a correction for a loudspeaker that is nearer would).
	std::vector<double> later(h.size(), 0.0);
	for (size_t i = 3; i < h.size(); ++i) later[i] = h[i - 3];
	const auto c = std::make_shared<Correction>();
	ASSERT_TRUE(read_correction({filter_file("Even.wav", 44100, {h, later})}, *c));
	const auto ready = c->ready(44100);
	ASSERT_TRUE(ready);
	EXPECT_EQ(ready->plan->delay, half);
	const auto stage = make_corrector(pcm(44100, 2), c);
	ASSERT_TRUE(stage);
	// A click at frame 10000 in both channels.
	const size_t frames = 20000, click = 10000;
	std::vector<uint8_t> bytes(frames * 4, 0), out;
	const int16_t loud = 20000;
	std::memcpy(bytes.data() + click * 4, &loud, 2);
	std::memcpy(bytes.data() + click * 4 + 2, &loud, 2);
	stage->process(bytes.data(), bytes.size(), out);
	stage->finish(out);
	ASSERT_EQ(out.size(), frames * 2 * 4);
	size_t loudest[2] = {0, 0};
	float most[2] = {0, 0};
	for (size_t i = 0; i < frames; ++i)
		for (int ch = 0; ch < 2; ++ch) {
			float v;
			std::memcpy(&v, out.data() + (i * 2 + ch) * 4, 4);
			if (std::fabs(v) > most[ch]) {
				most[ch] = std::fabs(v);
				loudest[ch] = i;
			}
		}
	EXPECT_EQ(loudest[0], click);                        // where it was
	EXPECT_EQ(loudest[1], click + 3);                    // and the three samples between the channels are kept
}

// A channel with nothing in it, or with nothing but noise far below the others, has no loudest point to go by.
TEST(Correction, ASilentChannelDoesNotSayTheDelay) {
	std::vector<double> h(2001, 0.0), silent(2001, 0.0), hiss(2001, 0.0);
	h[1000] = 0.8;
	h[1003] = 0.1;
	hiss[7] = 0.8 * 1e-4;
	int n = 0;
	for (const auto& other : {silent, hiss}) {
		const auto c = std::make_shared<Correction>();
		ASSERT_TRUE(read_correction({filter_file("Quiet-" + std::to_string(n++) + ".wav", 44100, {h, other})}, *c));
		const auto ready = c->ready(44100);
		ASSERT_TRUE(ready);
		EXPECT_EQ(ready->plan->delay, 1000u);
	}
}

TEST(Correction, TheEndWhereNothingIsLeftIsLeftOut) {
	std::vector<double> h(50000, 0.0);
	h[0] = 0.7;
	h[1] = -0.2;
	h[999] = 0.01;
	h[30000] = 1e-12;                                    // 237 dB below the loudest point: nothing
	Correction c;
	ASSERT_TRUE(read_correction({filter_file("padded.wav", 44100, {h})}, c));
	const auto ready = c.ready(44100);
	ASSERT_TRUE(ready);
	EXPECT_EQ(ready->points, 1000u);
}

TEST(Correction, FindsTheFilesOfAFolder) {
	const auto dir = test_files::temp_dir() / "a correction";
	std::filesystem::create_directories(dir);
	for (const char* name : {"b R.wav", "a L.wav", "notes.txt", "c.flac"}) test_files::write_file(std::string("a correction/") + name, {1});
	const std::vector<std::string> found = correction_files_in(dir.generic_string());
	ASSERT_EQ(found.size(), 3u);
	EXPECT_EQ(std::filesystem::path(found[0]).filename(), "a L.wav");
	EXPECT_EQ(std::filesystem::path(found[2]).filename(), "c.flac");
}
