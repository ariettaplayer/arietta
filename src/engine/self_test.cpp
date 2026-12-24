// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/self_test.h"

#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cerrno>
#include <filesystem>
#include <mutex>
#include <thread>

#include <fcntl.h>
#ifdef _WIN32
#include <io.h>
#include <sys/stat.h>
#else
#include <unistd.h>
#endif

#include "engine/channel_mask.h"
#include "engine/fft.h"
#include "engine/player.h"

namespace arietta {

namespace {

// A sequence of numbers of its own for each channel (splitmix64): nothing else makes the same.
struct Sequence {
	uint64_t state;
	explicit Sequence(uint64_t seed) : state(seed) {}
	uint64_t next() {
		uint64_t z = (state += 0x9E3779B97F4A7C15ull);
		z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
		z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
		return z ^ (z >> 31);
	}
};

std::string fixed(double value, int decimals) {
	char text[48];
	std::snprintf(text, sizeof text, "%.*f", decimals, value);
	return text;
}

std::string khz(uint32_t rate) { return rate % 1000 == 0 ? std::to_string(rate / 1000) : fixed(rate / 1000.0, 1); }

std::string frames_words(long long frames, uint32_t rate) {
	return std::to_string(frames) + (frames == 1 ? " frame (" : " frames (") + fixed(1000.0 * double(frames) / rate, frames * 1000 < (long long)rate * 10 ? 2 : 1) + " ms)";
}

std::string dbfs(double linear) { return linear > 0 ? fixed(20 * std::log10(linear), 1) + " dBFS" : "nothing"; }

std::string channel_words(const ChannelLayout& layout, uint32_t channels, uint32_t c) {
	const std::string number = "channel " + std::to_string(c + 1);
	const Channel which = c < kMaxChannels ? layout[c] : Channel::Unknown;
	if (channels < 2 || which == Channel::Unknown) return number;
	return number + " (" + channel_name(which) + ")";
}

// Where a stretch of the sent noise lies best in a channel of what came back: its first sample at
// a frame of the recording between `lo` and `hi`. `r`: how alike they are there, from -1 (alike
// but turned over) to 1 (alike), whatever the gain.
struct Match {
	long long at = 0;
	double r = 0;
};

Match find(const double* seg, size_t k, const std::vector<double>& heard, long long lo, long long hi) {
	Match best;
	const long long m = (long long)heard.size();
	lo = std::max(lo, 0LL);
	hi = std::min(hi, m - (long long)k);
	if (k == 0 || hi < lo) return best;
	const size_t window = size_t(hi - lo) + k;
	const size_t n = RealFft::power_of_two_from(std::max<size_t>(window + k, 4));
	RealFft fft(n);
	std::vector<double> a(n, 0.0), b(n, 0.0), sa(n + 2), sb(n + 2), corr(n);
	std::copy(heard.begin() + lo, heard.begin() + lo + (long long)window, a.begin());
	std::copy(seg, seg + k, b.begin());
	fft.forward(a.data(), sa.data());
	fft.forward(b.data(), sb.data());
	for (size_t i = 0; i < n + 2; i += 2) {
		const double re_a = sa[i], im_a = sa[i + 1], re_b = sb[i], im_b = sb[i + 1];
		sa[i] = re_a * re_b + im_a * im_b;
		sa[i + 1] = im_a * re_b - re_a * im_b;
	}
	fft.inverse(sa.data(), corr.data());
	double seg_energy = 0;
	for (size_t i = 0; i < k; ++i) seg_energy += seg[i] * seg[i];
	if (seg_energy <= 0) return best;
	std::vector<double> sums(window + 1, 0.0);
	for (size_t i = 0; i < window; ++i) sums[i + 1] = sums[i] + a[i] * a[i];
	for (size_t j = 0; j + k <= window; ++j) {
		const double e = sums[j + k] - sums[j];
		if (e <= seg_energy * 1e-12) continue;
		const double r = corr[j] / std::sqrt(seg_energy * e);
		if (std::abs(r) > std::abs(best.r)) best = {lo + (long long)j, r};
	}
	return best;
}

// How alike sent and heard are over sent frames [from, to) at a lag (heard = sent + lag).
double alike(const std::vector<double>& s, const std::vector<double>& h, size_t from, size_t to, long long lag) {
	double sh = 0, ss = 0, hh = 0;
	for (size_t n = from; n < to; ++n) {
		const long long at = (long long)n + lag;
		if (at < 0 || at >= (long long)h.size()) continue;
		sh += s[n] * h[at];
		ss += s[n] * s[n];
		hh += h[at] * h[at];
	}
	return ss > 0 && hh > 0 ? sh / std::sqrt(ss * hh) : 0.0;
}

// x of m x = b, by elimination with the largest pivot (m is small: a row per channel).
std::vector<double> solve(std::vector<std::vector<double>> m, std::vector<double> b) {
	const size_t n = b.size();
	for (size_t col = 0; col < n; ++col) {
		size_t pivot = col;
		for (size_t r = col + 1; r < n; ++r)
			if (std::abs(m[r][col]) > std::abs(m[pivot][col])) pivot = r;
		if (std::abs(m[pivot][col]) < 1e-300) continue;
		std::swap(m[col], m[pivot]);
		std::swap(b[col], b[pivot]);
		for (size_t r = 0; r < n; ++r) {
			if (r == col || m[r][col] == 0) continue;
			const double f = m[r][col] / m[col][col];
			for (size_t k = col; k < n; ++k) m[r][k] -= f * m[col][k];
			b[r] -= f * b[col];
		}
	}
	std::vector<double> x(n, 0.0);
	for (size_t r = 0; r < n; ++r)
		if (std::abs(m[r][r]) >= 1e-300) x[r] = b[r] / m[r][r];
	return x;
}

struct Piece {
	size_t from, to;   // frames of the sent noise
	long long lag;     // heard there at frame + lag
};

}  // namespace

Pattern make_pattern(const AudioFormat& format, double level_db, double seconds, uint64_t seed) {
	Pattern p;
	p.format = format;
	p.format.kind = SampleKind::PCM;
	const unsigned bits = format.bits == 16 ? 16 : 24;
	p.format.bits = bits;
	p.format.pcm = bits == 16 ? PcmFormat::S16 : PcmFormat::S32;
	const double full = std::ldexp(1.0, int(bits) - 1) - 1;
	p.peak = std::max<int32_t>(1, (int32_t)std::lround(full * std::pow(10.0, std::min(level_db, 0.0) / 20.0)));
	const uint32_t rate = std::max<uint32_t>(format.rate, 1);
	const uint32_t channels = std::max<uint32_t>(format.channels, 1);
	p.lead = rate / 2;
	p.frames = std::max<size_t>(size_t(seconds * rate), 4096);
	p.tail = rate * 3 / 10;
	p.samples.assign(p.total_frames() * channels, 0);
	const uint64_t span = 2 * uint64_t(p.peak) + 1;
	for (uint32_t c = 0; c < channels; ++c) {
		Sequence numbers(seed ^ (0xA0761D6478BD642Full * (c + 1)) ^ (uint64_t(rate) << 20) ^ bits);
		for (size_t n = 0; n < p.frames; ++n) p.samples[(p.lead + n) * channels + c] = int32_t(numbers.next() % span) - p.peak;
	}
	return p;
}

bool write_pattern_wav(const Pattern& pattern, const std::string& path, std::string* error) {
	const AudioFormat& f = pattern.format;
	const unsigned bytes = f.bits == 16 ? 2 : 3;
	std::vector<uint8_t> out;
	const auto put = [&](uint64_t value, unsigned n) {
		for (unsigned i = 0; i < n; ++i) out.push_back(uint8_t(value >> (8 * i)));
	};
	const auto text = [&](const char* four) { out.insert(out.end(), four, four + 4); };
	const uint64_t data = uint64_t(pattern.samples.size()) * bytes;
	text("RIFF");
	put(4 + 8 + 40 + 8 + data, 4);
	text("WAVE");
	text("fmt ");
	put(40, 4);
	put(0xFFFE, 2);                                        // WAVE_FORMAT_EXTENSIBLE: the loudspeakers named
	put(f.channels, 2);
	put(f.rate, 4);
	put(uint64_t(f.rate) * f.channels * bytes, 4);
	put(f.channels * bytes, 2);
	put(bytes * 8, 2);
	put(22, 2);
	put(f.bits, 2);
	put(mask_of_layout(f.speakers(), f.channels), 4);
	static const uint8_t kPcm[16] = {1, 0, 0, 0, 0, 0, 0x10, 0, 0x80, 0, 0, 0xAA, 0, 0x38, 0x9B, 0x71};
	out.insert(out.end(), kPcm, kPcm + 16);
	text("data");
	put(data, 4);
	out.reserve(out.size() + data);
	for (int32_t s : pattern.samples) put(uint32_t(s), bytes);
	// A new file only: the temporary folder is everybody's, and a file there under this name (or a
	// link that leads elsewhere) is somebody else's. The system's own "create, or fail if there is
	// one" (which refuses a link too): std::ios::noreplace failed for every file with MinGW.
	const std::filesystem::path where(path);
#ifdef _WIN32
	const int fd = ::_wopen(where.c_str(), _O_WRONLY | _O_CREAT | _O_EXCL | _O_BINARY | _O_NOINHERIT, _S_IREAD | _S_IWRITE);
#else
	const int fd = ::open(where.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
#endif
	if (fd < 0) {
		if (error) *error = errno == EEXIST ? path + " is there already, and is left as it is" : "cannot write " + path;
		return false;
	}
	bool written = true;
	for (size_t at = 0; at < out.size();) {
		const unsigned piece = (unsigned)std::min<size_t>(out.size() - at, 1u << 20);
#ifdef _WIN32
		const int n = ::_write(fd, out.data() + at, piece);
#else
		const ssize_t n = ::write(fd, out.data() + at, piece);
		if (n < 0 && errno == EINTR) continue;
#endif
		if (n <= 0) {
			written = false;
			break;
		}
		at += (size_t)n;
	}
#ifdef _WIN32
	if (::_close(fd) != 0) written = false;
#else
	if (::close(fd) != 0) written = false;
#endif
	if (!written) {
		std::error_code e;
		std::filesystem::remove(where, e);
		if (error) *error = "cannot write " + path;
		return false;
	}
	return true;
}

Verdict judge_recording(const Pattern& sent, const Recording& heard) {
	Verdict v;
	const uint32_t C = sent.format.channels, H = heard.channels, rate = sent.format.rate;
	const unsigned bits = sent.format.bits;
	const size_t M = heard.frames(), frames = sent.frames;
	const auto say = [&](const std::string& what) { v.findings.push_back(what); };
	if (heard.gaps > 0)
		say("the recording itself lost samples " + (heard.gaps == 1 ? std::string("once") : std::to_string(heard.gaps) + " times") +
		    " (its device did not keep up): what is said below may be its fault and not the output's");
	if (!heard.error.empty()) say("the recording said: " + heard.error);
	if (M == 0 || H == 0) {
		v.summary = "nothing came back";
		say("the recording is empty");
		return v;
	}
	if (heard.rate != rate) {
		v.resampled = true;
		v.summary = "resampled";
		say("it came back at " + khz(heard.rate) + " kHz, sent at " + khz(rate) + " kHz: resampled on the way, so no sample is as it was sent");
		return v;
	}
	int64_t peak = 0;
	for (int32_t x : heard.samples) peak = std::max<int64_t>(peak, std::abs(int64_t(x)));
	if (peak == 0) {
		v.summary = "nothing came back";
		say("only digital silence came back");
		return v;
	}

	// Both as numbers of full scale, one row per channel.
	const double sent_step = std::ldexp(1.0, -int(bits - 1));
	std::vector<std::vector<double>> s(C, std::vector<double>(frames)), h(H, std::vector<double>(M));
	for (uint32_t c = 0; c < C; ++c)
		for (size_t n = 0; n < frames; ++n) s[c][n] = sent.at(n, c) * sent_step;
	for (uint32_t c = 0; c < H; ++c)
		for (size_t n = 0; n < M; ++n) h[c][n] = heard.samples[n * H + c] * 0x1p-31;

	// Where the noise begins in the recording: a stretch of it looked for in every channel, from
	// its beginning (or further in, where the recording began late).
	const size_t k = std::min<size_t>(frames, 16384);
	Match sync;
	size_t sync_at = 0;
	for (size_t at : {size_t(0), frames / 3, 2 * frames / 3}) {
		if (at + k > frames) continue;
		for (uint32_t c = 0; c < C && std::abs(sync.r) < 0.5; ++c)
			for (uint32_t ch = 0; ch < H; ++ch) {
				const Match m = find(s[c].data() + at, k, h[ch], 0, (long long)M);
				if (std::abs(m.r) > std::abs(sync.r)) {
					sync = m;
					sync_at = at;
				}
			}
		if (std::abs(sync.r) >= 0.5) break;
	}
	if (std::abs(sync.r) < 0.3) {
		v.summary = "not found";
		say("what came back is not the pattern: sound at its loudest " + dbfs(double(peak) * 0x1p-31) + ", and nothing in it is like what was sent");
		return v;
	}
	v.found = true;
	const long long lag0 = sync.at - (long long)sync_at;

	// Which channel came back where, and how loud: from a quarter of a second after the start.
	const size_t first = (size_t)std::max<long long>(0, -lag0);
	const size_t mapped_to = std::min<size_t>(frames, std::min<size_t>(first + std::max<size_t>(k, rate / 4), (size_t)std::max<long long>(0, (long long)M - lag0)));
	// Each channel heard as a sum of the channels sent, by least squares over all of them at once
	// (two sequences of noise are never quite independent over a stretch, so the share of one in
	// a channel measured alone would show a little of every other).
	std::vector<std::vector<double>> a(C, std::vector<double>(H, 0.0));
	{
		std::vector<std::vector<double>> gram(C, std::vector<double>(C, 0.0));
		for (uint32_t c = 0; c < C; ++c)
			for (uint32_t d = c; d < C; ++d) {
				double sum = 0;
				for (size_t n = first; n < mapped_to; ++n) sum += s[c][n] * s[d][n];
				gram[c][d] = gram[d][c] = sum;
			}
		for (uint32_t ch = 0; ch < H; ++ch) {
			std::vector<std::vector<double>> m = gram;
			std::vector<double> b(C, 0.0);
			for (uint32_t c = 0; c < C; ++c)
				for (size_t n = first; n < mapped_to; ++n) b[c] += s[c][n] * h[ch][(size_t)((long long)n + lag0)];
			const std::vector<double> x = solve(m, b);
			for (uint32_t c = 0; c < C; ++c) a[c][ch] = x[c];
		}
	}
	std::vector<int> source(H, -1);
	std::vector<double> gain(H, 0.0);
	int strongest = -1;
	for (uint32_t ch = 0; ch < H; ++ch) {
		for (uint32_t c = 0; c < C; ++c)
			if (source[ch] < 0 || std::abs(a[c][ch]) > std::abs(a[source[ch]][ch])) source[ch] = (int)c;
		if (std::abs(a[source[ch]][ch]) < 1e-4) source[ch] = -1;   // none of it there (-80 dB)
		else gain[ch] = a[source[ch]][ch];
		if (source[ch] >= 0 && (strongest < 0 || std::abs(gain[ch]) > std::abs(gain[strongest]))) strongest = (int)ch;
	}
	if (strongest < 0) {
		v.found = false;
		v.summary = "not found";
		say("the pattern was found for a moment and then not again");
		return v;
	}

	// Followed through: stretch by stretch, and where a stretch is not where it should be, where
	// it went (samples lost or added on the way).
	const std::vector<double>& ss = s[source[strongest]];
	const std::vector<double>& hs = h[strongest];
	const double sign = gain[strongest] < 0 ? -1.0 : 1.0;
	const size_t block = std::max<size_t>(1024, rate / 40);
	std::vector<Piece> pieces;
	const auto keep = [&](size_t from, size_t to, long long lag) {
		if (to <= from) return;
		if (!pieces.empty() && pieces.back().to == from && pieces.back().lag == lag) pieces.back().to = to;
		else pieces.push_back({from, to, lag});
	};
	long long lag = lag0;
	size_t unmatched = 0, missing_end = 0;
	size_t n0 = first;
	while (n0 < frames) {
		const size_t n1 = std::min(frames, n0 + block);
		if ((long long)n1 + lag > (long long)M) {
			missing_end = frames - n0;
			break;
		}
		if (sign * alike(ss, hs, n0, n1, lag) >= 0.4) {
			keep(n0, n1, lag);
			n0 = n1;
			continue;
		}
		const size_t half = n0 + (n1 - n0) / 2;
		const Match m = find(ss.data() + half, n1 - half, hs, (long long)half + lag - rate, (long long)half + lag + rate);
		const long long moved = m.at - (long long)half;
		if (sign * m.r >= 0.4 && moved != lag) {
			// Where it moved: the frame that leaves the least difference before and after, looked
			// for from the stretch before (taken as it was, it may hold the beginning of the move).
			const long long delta = moved - lag;
			const size_t lost = delta < 0 ? size_t(-delta) : 0;
			size_t from = n0;
			if (!pieces.empty() && pieces.back().to == n0 && pieces.back().lag == lag) {
				from = std::max(pieces.back().from, n0 >= block ? n0 - block : size_t(0));
				pieces.back().to = from;
				if (pieces.back().to <= pieces.back().from) pieces.pop_back();
			}
			const double g = gain[strongest];
			const auto miss = [&](size_t n, long long at_lag) {
				const long long at = (long long)n + at_lag;
				if (at < 0 || at >= (long long)M) return 1.0;
				const double e = hs[(size_t)at] - g * ss[n];
				return e * e;
			};
			std::vector<double> before(n1 - from + 1, 0.0), after(n1 - from + 1, 0.0);
			for (size_t n = from; n < n1; ++n) before[n - from + 1] = before[n - from] + miss(n, lag);
			for (size_t n = n1; n-- > from;) after[n - from] = after[n - from + 1] + miss(n, moved);
			// Frames that did not come back are compared with nothing: the move begins after them.
			size_t change = from;
			const auto cost = [&](size_t p) { return before[p - from] + after[std::min(p + lost, n1) - from]; };
			// Of places alike, the last: frames that came twice match both before and after.
			for (size_t p = from; p + lost <= n1; ++p)
				if (cost(p) <= cost(change)) change = p;
			keep(from, change, lag);
			keep(change + lost, n1, moved);
			const std::string when = " at " + fixed(double(change) / rate, 3) + " s into the noise";
			if (delta < 0) say(frames_words(-delta, rate) + " did not come back" + when);
			else {
				const long long extra = (long long)change + lag;
				bool silent = true, again = extra - delta >= 0;
				for (long long at = extra; at < extra + delta && at < (long long)M; ++at)
					for (uint32_t ch = 0; ch < H; ++ch) {
						silent = silent && heard.samples[(size_t)at * H + ch] == 0;
						again = again && heard.samples[(size_t)at * H + ch] == heard.samples[(size_t)(at - delta) * H + ch];
					}
				say(silent ? "a gap of silence came in, " + frames_words(delta, rate) + when
				           : again ? frames_words(delta, rate) + " came back twice" + when : frames_words(delta, rate) + " came in that were not sent" + when);
			}
			lag = moved;
			n0 = n1;
			continue;
		}
		unmatched += n1 - n0;
		n0 = n1;
	}

	// Every sample of the stretches found, against what was sent: the gain of each channel by
	// least squares, then what differs beyond it. A gain of less than a thousandth of a dB is
	// none (what the least squares make of rounding or dither on the way).
	const int shift = 32 - int(bits);
	// A capture device that records fewer bits than the pattern has (a 16-bit digital input) tells
	// nothing of the bits below its own: those are compared as far as it records them.
	const bool narrow = heard.bits > 0 && heard.bits < bits;
	const int below = narrow ? 32 - int(heard.bits) : 0;
	std::vector<double> used(H, 1.0);
	for (uint32_t ch = 0; ch < H; ++ch) {
		if (source[ch] < 0) continue;
		const std::vector<double>& sc = s[source[ch]];
		double sh = 0, s2 = 0;
		for (const Piece& p : pieces)
			for (size_t n = p.from; n < p.to; ++n) {
				sh += sc[n] * h[ch][(size_t)((long long)n + p.lag)];
				s2 += sc[n] * sc[n];
			}
		if (s2 > 0) gain[ch] = sh / s2;
		used[ch] = std::abs(20 * std::log10(std::abs(gain[ch]))) < 0.001 ? (gain[ch] < 0 ? -1.0 : 1.0) : gain[ch];
	}
	uint32_t ored = 0;
	double e_sum = 0, e2_sum = 0, e_max = 0, d2_sum = 0, signal2 = 0;
	uint64_t compared = 0, differing = 0, steps = 0;
	for (uint32_t ch = 0; ch < H; ++ch) {
		if (source[ch] < 0) continue;
		const std::vector<double>& sc = s[source[ch]];
		const double g = used[ch];
		for (const Piece& p : pieces) {
			double last = 0;
			bool have_last = false;
			for (size_t n = p.from; n < p.to; ++n) {
				const size_t at = (size_t)((long long)n + p.lag);
				const int32_t x = heard.samples[at * H + ch];
				ored |= uint32_t(x);
				++compared;
				if ((int64_t(x) >> below) != ((int64_t(sent.at(n, (uint32_t)source[ch])) * (int64_t(1) << shift)) >> below)) ++differing;
				const double e = h[ch][at] - g * sc[n];
				e_sum += e;
				e2_sum += e * e;
				e_max = std::max(e_max, std::abs(e));
				signal2 += g * g * sc[n] * sc[n];
				if (have_last) {
					d2_sum += (e - last) * (e - last);
					++steps;
				}
				last = e;
				have_last = true;
			}
		}
	}
	v.samples = compared;
	v.differing = differing;
	v.bits_back = ored ? 32 - (unsigned)std::countr_zero(ored) : 0;

	// What came back where the pattern is silent, and in channels that hold none of it.
	long long covered_from = (long long)M, covered_to = 0;
	for (const Piece& p : pieces) {
		covered_from = std::min(covered_from, (long long)p.from + p.lag);
		covered_to = std::max(covered_to, (long long)p.to + p.lag);
	}
	int64_t peak_outside = 0, peak_stray = 0;
	for (size_t n = 0; n < M; ++n)
		for (uint32_t ch = 0; ch < H; ++ch) {
			const int64_t x = std::abs(int64_t(heard.samples[n * H + ch]));
			if (source[ch] < 0) peak_stray = std::max(peak_stray, x);
			else if ((long long)n < covered_from || (long long)n >= covered_to) peak_outside = std::max(peak_outside, x);
		}

	// In words. The channels first: where each went, mixed with what, turned over.
	const ChannelLayout sent_layout = sent.format.speakers();
	const ChannelLayout heard_layout = heard.channels == C && !(heard.layout[0] != Channel::Unknown) ? sent_layout : heard.layout;
	const auto sent_name = [&](uint32_t c) { return channel_words(sent_layout, C, c); };
	const auto heard_name = [&](uint32_t c) { return channel_words(heard_layout, H, c); };
	std::vector<std::string> brief;
	bool channels_as_sent = H == C;
	if (H != C) {
		say("it came back in " + std::to_string(H) + (H == 1 ? " channel" : " channels") + ", sent in " + std::to_string(C));
		brief.push_back(std::to_string(H) + " channels");
	}
	for (uint32_t c = 0; c < C; ++c) {
		std::vector<uint32_t> where;
		for (uint32_t ch = 0; ch < H; ++ch)
			if (source[ch] == (int)c) where.push_back(ch);
		if (where.empty()) {
			say(sent_name(c) + " did not come back");
			channels_as_sent = false;
		} else if (where.size() > 1 || where[0] != c) {
			std::string list;
			for (size_t i = 0; i < where.size(); ++i) list += (i == 0 ? "" : i + 1 == where.size() ? " and " : ", ") + heard_name(where[i]);
			say(sent_name(c) + " came back on " + list);
			channels_as_sent = false;
		}
	}
	if (!channels_as_sent) brief.push_back("channels moved");
	bool mixed = false;
	for (uint32_t ch = 0; ch < H; ++ch) {
		if (source[ch] < 0) continue;
		std::string others;
		for (uint32_t c = 0; c < C; ++c)
			if ((int)c != source[ch] && std::abs(a[c][ch]) > 0.003 * std::abs(a[source[ch]][ch])) others += (others.empty() ? "" : ", ") + sent_name(c) + " at " + fixed(20 * std::log10(std::abs(a[c][ch])), 1) + " dB";
		if (!others.empty()) {
			say(heard_name(ch) + " holds other channels mixed in: " + others);
			mixed = true;
		}
	}
	if (mixed) brief.push_back("channels mixed");
	bool turned = false;
	for (uint32_t ch = 0; ch < H; ++ch)
		if (source[ch] >= 0 && gain[ch] < 0) {
			say(heard_name(ch) + " came back with its polarity turned over");
			turned = true;
		}
	if (turned) brief.push_back("polarity turned over");
	for (uint32_t ch = 0; ch < H; ++ch)
		if (source[ch] < 0 && peak_stray > 0) {
			say(heard_name(ch) + " holds none of the pattern, and sound at its loudest " + dbfs(double(peak_stray) * 0x1p-31));
			break;
		}

	// The gain.
	double g_low = 0, g_high = 0;
	bool any = false;
	for (uint32_t ch = 0; ch < H; ++ch)
		if (source[ch] >= 0) {
			const double db = 20 * std::log10(std::abs(gain[ch]));
			g_low = any ? std::min(g_low, db) : db;
			g_high = any ? std::max(g_high, db) : db;
			any = true;
		}
	const bool gained = any && (std::abs(g_low) >= 0.001 || std::abs(g_high) >= 0.001);
	if (gained) {
		if (g_high - g_low < 0.005) {
			v.gain_db = (g_low + g_high) / 2;
			say("a gain of " + fixed(v.gain_db, 2) + " dB" + (H > 1 ? " on every channel" : ""));
			brief.push_back(fixed(v.gain_db, 2) + " dB");
		} else {
			for (uint32_t ch = 0; ch < H; ++ch)
				if (source[ch] >= 0) say("a gain of " + fixed(20 * std::log10(std::abs(gain[ch])), 2) + " dB on " + heard_name(ch));
			brief.push_back("a gain");
		}
	}

	// Samples lost or added (said above, where they were), what could not be followed, and a
	// recording that began late or ended early.
	if (pieces.size() > 1 || unmatched > 0) brief.push_back("samples lost or added");
	if (unmatched > 0) say(fixed(double(unmatched) / rate, 3) + " s of the noise could not be found in what came back");
	if (first > 0) say("the recording began " + fixed(double(first) / rate, 3) + " s into the noise: what came before it was not heard here");
	if (missing_end > 0) say("the recording ends " + fixed(double(missing_end) / rate, 3) + " s before the noise does");

	// What differs from the pattern beyond the gain: the bits, and what kind of difference it is,
	// by its average (a cut lies half a step below), its size (rounding: a third of a step at
	// RMS, dither: a half) and its colour (noise-shaped dither is loudest at the top).
	double dither_reach = 0;   // how far the dither on the way reaches, in full scale (0: none found)
	if (differing > 0 && compared > 0) {
		const unsigned back = std::max(v.bits_back, 1u);
		const double step = std::ldexp(1.0, -int(back - 1));
		const std::string at_bits = std::to_string(back) + " bits";
		const bool fewer = back < bits;
		const double mean = e_sum / double(compared) / step, rms = std::sqrt(e2_sum / double(compared)) / step, most = e_max / step;
		const double colour = steps && e2_sum > 0 ? d2_sum / double(steps) / (e2_sum / double(compared)) : 0.0;
		const std::string how_much = fixed(rms, 2) + " of a step of " + at_bits + " on average (RMS), " + fixed(most, 1) + " at most";
		const std::string after = gained ? "after the gain, " : "";
		if (e_max == 0) {
			// Nothing but the gain (one of a power of two, or a turned polarity) changed them.
			if (gained) say("otherwise exact: every sample is the one sent times the gain");
		} else if (most <= 1.5 && mean < -0.3) {
			say(gained ? after + "cut to " + at_bits + " (truncated), without dither"
			           : "cut to " + at_bits + ": the lowest " + std::to_string(bits - std::min(back, bits)) + " bits of every sample were dropped, without dither");
			brief.push_back("cut to " + at_bits);
		} else if (most <= 1.5 && rms < 0.36) {
			say(after + (fewer && !gained ? "reduced to " + at_bits + " by rounding" : "rounded to " + at_bits) + ", without dither");
			brief.push_back("rounded to " + at_bits);
		} else if (most <= 2.5) {
			dither_reach = 2.5 * step;
			say(after + (fewer && !gained ? "reduced to " + at_bits + " with dither" : "dither at " + at_bits) + ": " + how_much);
			brief.push_back("dither at " + at_bits);
		} else if (most <= 40 && rms <= 8 && colour > 2.6) {
			dither_reach = 1.5 * most * step;
			say(after + "noise-shaped dither at " + at_bits + ": " + how_much);
			brief.push_back("noise-shaped dither at " + at_bits);
		} else {
			const double rel = signal2 > 0 ? 10 * std::log10(e2_sum / signal2) : 0.0;
			say("the sound itself was changed: what differs from the pattern lies " + fixed(-rel, 1) + " dB below it (an equaliser, a filter or crossfeed on the way?)");
			brief.push_back("changed");
		}
		const double share = 100.0 * double(differing) / double(compared);
		say(std::to_string(differing) + " of " + std::to_string(compared) + " samples (" + fixed(share, share < 1 ? 3 : 1) + " %) are not as sent");
	}
	if (peak_outside > 0) {
		const double loudest = double(peak_outside) * 0x1p-31;
		const double step = v.bits_back ? std::ldexp(1.0, -int(v.bits_back - 1)) : 0.0;
		// Dither goes on over silence: at the pattern's own size there, it is no other sound.
		if (loudest <= dither_reach || (step > 0 && loudest <= 2.5 * step && (gained || differing > 0)))
			say("where the pattern is silent, the dither came back (" + dbfs(loudest) + " at its loudest)");
		else {
			say("sound came back where the pattern is silent, at its loudest " + dbfs(loudest) + " (another program playing to the same output?)");
			brief.push_back("other sound");
		}
	}

	const bool as_sent = v.found && differing == 0 && compared == uint64_t(frames) * C && channels_as_sent && !mixed && !turned && !gained && pieces.size() == 1 &&
	                     unmatched == 0 && missing_end == 0 && first == 0 && peak_outside == 0 && peak_stray == 0 && heard.gaps == 0 && heard.error.empty();
	v.exact = as_sent && !narrow;
	v.capture_narrower = narrow;
	if (v.exact) {
		v.findings.clear();
		v.summary = "bit-perfect: every one of the " + std::to_string(compared) + " samples came back as it was sent";
	} else if (as_sent) {
		v.findings.clear();
		say("the capture device records " + std::to_string(heard.bits) + " bits of a sample, and the pattern has " + std::to_string(bits) +
		    ": what became of the bits below cannot be told from this recording");
		v.summary = "as sent in the top " + std::to_string(heard.bits) + " bits of every sample, all the capture device records: cannot be told beyond that";
	} else {
		if (brief.empty() && v.findings.empty()) say("not every sample could be compared");
		std::string text;
		for (const std::string& b : brief) text += (text.empty() ? "" : ", ") + b;
		v.summary = "not bit-perfect" + (text.empty() ? std::string() : " (" + text + ")");
	}
	return v;
}

namespace {

// The output the player plays the pattern to, as it is, with a recording of what comes back
// begun whenever a stream is opened (the player may open more than one before the first sample:
// the last is the one that plays).
class TappedOutput final : public Output {
public:
	TappedOutput(std::unique_ptr<Output> real, std::unique_ptr<Capture> capture, double longest)
	    : real_(std::move(real)), capture_(std::move(capture)), longest_(longest) {}
	~TappedOutput() override { stop_recording(); }

	bool open(const AudioFormat& fmt, std::string* error) override {
		stop_recording();
		if (!real_->open(fmt, error)) return false;
		// At the rate the sound system runs at, where it says: a recording at another rate would
		// be resampled by the recording itself.
		const OutputPath p = real_->path();
		const uint32_t rate = p.system_rate ? p.system_rate : fmt.rate;
		std::string why;
		std::lock_guard lock(mutex_);
		recording_ = capture_->start(rate, fmt.channels, fmt.speakers(), longest_, &why);
		if (!recording_) {
			// Nothing is played that nothing records: the output is let go of before a sample.
			real_->close();
			problem_ = "the recording could not begin: " + (why.empty() ? std::string("no reason given") : why);
			if (error) *error = problem_;
			return false;
		}
		problem_.clear();
		return true;
	}
	void close() override {
		real_->close();
		stop_recording();
	}
	bool is_open() const override { return real_->is_open(); }
	const AudioFormat& format() const override { return real_->format(); }
	bool write(const uint8_t* data, size_t bytes, const std::atomic<bool>& abort) override { return real_->write(data, bytes, abort); }
	void asked(bool waiting) override { real_->asked(waiting); }
	void finish() override { real_->finish(); }
	bool finished() const override { return real_->finished(); }
	void discard() override { real_->discard(); }
	void set_paused(bool paused) override { real_->set_paused(paused); }
	double bytes_per_second() const override { return real_->bytes_per_second(); }
	uint64_t written_bytes() const override { return real_->written_bytes(); }
	uint64_t played_bytes() const override { return real_->played_bytes(); }
	double starved_seconds() const override { return real_->starved_seconds(); }
	DeviceCaps capabilities() const override { return real_->capabilities(); }
	bool failed() const override { return real_->failed(); }
	std::string last_error() const override { return real_->last_error(); }
	bool can_retry() const override { return real_->can_retry(); }
	std::string moved() const override { return real_->moved(); }
	double steady_after() const override { return real_->steady_after(); }
	bool set_gain(double linear) override { return real_->set_gain(linear); }
	void begin_softly() override { real_->begin_softly(); }
	OutputPath path() const override { return real_->path(); }

	Recording take(std::string* problem) {
		stop_recording();
		std::lock_guard lock(mutex_);
		if (problem) *problem = problem_;
		return std::move(last_);
	}

private:
	void stop_recording() {
		std::lock_guard lock(mutex_);
		if (!recording_) return;
		last_ = capture_->stop();
		recording_ = false;
	}
	std::unique_ptr<Output> real_;
	std::unique_ptr<Capture> capture_;
	double longest_;
	std::mutex mutex_;
	bool recording_ = false;
	Recording last_;
	std::string problem_;
};

std::string temp_folder(const std::string& asked) {
	if (!asked.empty()) return asked;
	std::error_code ec;
	const std::filesystem::path t = std::filesystem::temp_directory_path(ec);
	return ec ? std::string(".") : t.generic_string();
}

}  // namespace

std::vector<AudioFormat> self_test_tries(const DeviceCaps& caps, const SelfTestOptions& options) {
	std::vector<AudioFormat> out;
	if (options.rate) {
		// The one rate asked for, whether the output lists it or not: the way to see what
		// becomes of a rate the device does not take.
		for (unsigned bits : {24u, 16u}) {
			if (options.bits && options.bits != bits) continue;
			// (A card of fewer bits: its own, as check_tries; the 24-bit pattern would be dithered.)
			if (!options.bits && bits == 24 && caps.max_bits && caps.max_bits < 24) continue;
			AudioFormat f;
			f.kind = SampleKind::PCM;
			f.bits = bits;
			f.pcm = bits == 16 ? PcmFormat::S16 : PcmFormat::S32;
			f.rate = options.rate;
			// Two channels, or as the device check sends them (a device that names only more).
			const CheckPair pair = check_pair(caps);
			f.channels = pair.channels;
			f.layout = pair.layout;
			out.push_back(f);
			if (!options.bits) break;   // 24 bits, or what the device takes
		}
		return out;
	}
	CheckOptions how;
	for (const CheckTry& t : check_tries(caps, how)) {
		if (t.format.kind != SampleKind::PCM || t.dop) continue;
		if (options.bits && t.format.bits != options.bits) continue;
		out.push_back(t.format);
	}
	return out;
}

std::string self_test_warning(double level_db) {
	return "THIS IS HEARD: a pattern of noise is played through the output, " + fixed(-level_db, 0) +
	       " dB below full scale at its loudest, and what comes back is compared with it.\n"
	       "Turn the volume down first, and take off headphones.";
}

std::vector<SelfTestResult> self_test(Route route, const std::string& id, const SelfTestOptions& options, const std::function<void(Player&)>& configure,
                                      const std::function<void(const std::string&)>& say, const std::atomic<bool>& stop) {
	std::vector<SelfTestResult> results;
	std::string why;
	DeviceCaps caps;
	bool listed = false;
	for (DeviceCaps& c : list_outputs(route, &why))
		if (id.empty() ? c.is_default : c.id == id) {
			caps = std::move(c);
			listed = true;
		}
	if (!listed) {
		std::unique_ptr<Output> out = open_output(route, id, options.output, &why);
		if (!out) {
			say("No such output here: " + why);
			return results;
		}
		caps = out->capabilities();
		if (caps.name.empty()) caps.name = id;
	}
	say("The output: " + (caps.name.empty() ? (id.empty() ? std::string("the default") : id) : caps.name) + " (" + route_words(route) + ")");
	{
		std::unique_ptr<Capture> capture = open_capture(route, id, options.capture, &why);
		if (!capture) {
			say("Nothing to record what comes back: " + why);
			return results;
		}
		say("What comes back is recorded from " + capture->name() + ".");
	}
	const std::vector<AudioFormat> tries = self_test_tries(caps, options);
	if (tries.empty()) {
		say(caps.refused_all ? "It refused every format it was asked for (its report says which, and what it answered): nothing was tried."
		                     : "It says nothing of the rates it takes (in use by another program?): nothing was tried.");
		return results;
	}
	const double each = 0.5 + options.seconds + 0.3 + 1.0;
	say("Playing " + std::to_string(tries.size()) + (tries.size() == 1 ? " pattern" : " patterns") + ", about " + std::to_string(int(std::ceil(tries.size() * each))) +
	    " seconds, through the stages and settings music plays with.");
	const std::string folder = temp_folder(options.folder);
	bool told_dsd = false;
	for (size_t i = 0; i < tries.size() && !stop; ++i) {
		SelfTestResult r;
		r.tried = tries[i];
		const Pattern pattern = make_pattern(tries[i], options.level_db, options.seconds);
		r.tried = pattern.format;
		const std::string file = folder + "/arietta-self-test-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".wav";
		std::string error;
		if (!write_pattern_wav(pattern, file, &error)) {
			say(error);
			break;
		}
		std::unique_ptr<Output> out = open_output(route, id, options.output, &why);
		std::unique_ptr<Capture> capture = out ? open_capture(route, id, options.capture, &why) : nullptr;
		if (!out || !capture) {
			std::error_code ec;
			std::filesystem::remove(std::filesystem::path(file), ec);
			say(pattern.format.describe() + ": " + why);
			break;
		}
		r.recorded_from = capture->name();
		const double longest = double(pattern.total_frames()) / pattern.format.rate + 30.0;
		auto tapped = std::make_unique<TappedOutput>(std::move(out), std::move(capture), longest);
		TappedOutput* tap = tapped.get();
		{
			Player player(std::move(tapped));
			if (configure) configure(player);
			if (player.dsd_output() != 0) {
				player.set_dsd_output(0);
				if (!told_dsd) say("\"Everything as DSD\" is left out of the test: DSD cannot be compared this way.");
				told_dsd = true;
			}
			std::mutex said_mutex;
			PlayerEvents events;
			events.on_track = [&](const NowPlaying& now) {
				std::lock_guard lock(said_mutex);
				r.played = true;
				r.path = now.output_path;
				r.said_exact = now.exact;
			};
			events.on_path_parts = [&](const NowPlaying& now) {
				std::lock_guard lock(said_mutex);
				r.path = now.output_path;
				r.said_exact = now.exact;
			};
			const std::string named = std::filesystem::path(file).filename().string();
			events.on_error = [&](const std::string& what) {
				// The player names the file it plays: here that is the pattern.
				std::string words = what;
				if (words.rfind(named + ": ", 0) == 0) words = "the pattern: " + words.substr(named.size() + 2);
				std::lock_guard lock(said_mutex);
				if (r.error.find(words) == std::string::npos) r.error += (r.error.empty() ? "" : "; ") + words;
			};
			events.on_notice = [&](const std::string& what) {
				std::lock_guard lock(said_mutex);
				r.notices.push_back(what);
			};
			player.set_events(std::move(events));
			TrackRef ref;
			ref.path = file;
			std::atomic<bool> done{false};
			std::thread playing([&] {
				player.run(std::vector<TrackRef>{ref});
				done = true;
			});
			while (!done) {
				if (stop) player.stop();
				std::this_thread::sleep_for(std::chrono::milliseconds(20));
			}
			playing.join();
			std::string problem;
			const Recording heard = tap->take(&problem);
			if (!problem.empty() && r.error.find(problem) == std::string::npos) r.error += (r.error.empty() ? "" : "; ") + problem;
			if (!stop && r.played) r.verdict = judge_recording(pattern, heard);
		}
		std::error_code ec;
		std::filesystem::remove(std::filesystem::path(file), ec);
		if (stop) {
			say(pattern.format.describe() + ": stopped");
			break;
		}
		say(pattern.format.describe() + ": " + (r.played ? r.verdict.summary : std::string("not played")));
		if (!r.path.empty()) say("    the player's own words for the way: " + r.path);
		for (const std::string& n : r.notices) say("    the player said: " + n);
		if (!r.error.empty()) say("    ! " + r.error);
		for (const std::string& f : r.verdict.findings) say("    ! " + f);
		if (r.played && r.said_exact && r.verdict.found && !r.verdict.exact && !(r.verdict.capture_narrower && r.verdict.differing == 0))
			say("    ! the player says nothing changes the samples on the way, and what came back says otherwise: worth a report");
		results.push_back(std::move(r));
	}
	size_t exact = 0, played = 0;
	for (const SelfTestResult& r : results) {
		played += r.played ? 1 : 0;
		exact += r.clean() ? 1 : 0;
	}
	say(std::to_string(results.size()) + " tried: " + std::to_string(exact) + " bit-perfect, " + std::to_string(played - exact) + " not, " +
	    std::to_string(results.size() - played) + " not played" + (stop ? " (stopped before the end)" : ""));
	return results;
}

}  // namespace arietta
