// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "city_light.h"

#include <algorithm>
#include <cmath>

void CityLight::follow(const SoundPictures& sound, bool staged) {
	const double now = sound.position();
	// (Also where it was not asked for a while: the card could not draw it.)
	const bool anew = sound.stretch() != stretch_ || now < at_ || now > at_ + 1;
	const double dt = anew ? 0 : std::min(now - at_, 0.1);
	stretch_ = sound.stretch();
	at_ = now;
	if (anew) {
		noted_ = 0;
		for (auto& side : trail) side = {};
		for (auto& side : last) side = {};
		rain = rise[0] = rise[1] = strongest_ = 0;
	}
	const auto unit = [](double v) { return float(std::clamp(v, 0.0, 1.0)); };
	const auto soon = [&](double seconds) { return anew ? 1.f : float(1 - std::exp(-dt / seconds)); };
	for (int side = 0; side < 2; ++side) {
		const auto curve = side ? sound.rightCurve() : sound.leftCurve();
		auto& to = side ? right : left;
		float most = 0;
		for (int i = 0; i < kColumns; ++i) {
			float v = 0;
			if (stretch_ && curve.size() == 2 * kColumns) v = std::pow(unit(std::max(std::abs(curve[2 * i].y() - 250), std::abs(curve[2 * i + 1].y() - 250)) / 235), 0.6f);   // (the curves go out from the middle)
			to[size_t(i)] += (v - to[size_t(i)]) * soon(v > to[size_t(i)] ? 0.015 : 0.10);
			most += v * v;
		}
		sides[side] += (unit(std::sqrt(most / kColumns) * 1.5) - sides[side]) * soon(0.25);
	}
	loud += (unit((sides[0] + sides[1]) / 2) - loud) * soon(0.5);
	const float beat = stretch_ ? unit(sound.beat()) : 0.f;
	bass += (beat - bass) * soon(beat > bass ? 0.008 : 0.15);
	time = float(std::fmod(now, 3600));

	const auto mean = [](const std::array<float, kColumns>& side, int from, int to) {
		float sum = 0;
		for (int i = from; i < to; ++i) sum += side[size_t(i)];
		return sum / float(to - from);
	};
	const float lows[2] = {mean(left, 0, 14), mean(right, 0, 14)}, highs[2] = {mean(left, 40, 58), mean(right, 40, 58)}, all[2] = {mean(left, 0, 60), mean(right, 0, 60)};
	const auto both = [](const float (&v)[2]) { return std::max(v[0], v[1]); };
	const auto learn = [&](Lately& of, float v) {
		of.mean += (v - of.mean) * soon(2.5);
		of.spread = anew ? 0 : of.spread + (std::abs(v - of.mean) - of.spread) * soon(2.5);
	};
	learn(lows_, both(lows));
	learn(highs_, both(highs));
	learn(louds_, both(all));
	const auto there = [&](float v) { return std::clamp((v - 0.03f) / 0.10f, 0.f, 1.f); };       // nothing where there is nothing
	const auto go = [&](float& v, float to, double up, double down) { v += (to - v) * soon(to > v ? up : down); };
	for (int side = 0; side < 2; ++side) go(rise[side], louds_(all[side]) * there(all[side]), 0.015, 0.14);
	const float wet = highs_(both(highs));
	go(rain, wet * wet * there(both(highs)), 0.03, 0.30);
	fallen = float(std::fmod(fallen + dt * (0.75 + 0.9 * rain), 600));

	// The last windows. Both sides by one scale, so that what is faint on one stays so; nothing for a hiss, which stands out nowhere.
	const float highest = std::max(*std::max_element(left.begin(), left.end()), *std::max_element(right.begin(), right.end()));
	strongest_ += (highest - strongest_) * soon(highest > strongest_ ? 0.05 : 4);
	const auto ease = [](float from, float to, float x) {
		const float t = std::clamp((x - from) / (to - from), 0.f, 1.f);
		return t * t * (3 - 2 * t);
	};
	for (int side = 0; side < 2; ++side) {
		const auto& all_of = side ? right : left;
		std::array<float, kThrees> strong, want{};
		for (size_t i = 0; i < strong.size(); ++i) strong[i] = std::max({all_of[3 * i], all_of[3 * i + 1], all_of[3 * i + 2]});
		for (int block = 0; block < kThrees; block += kBlock) {
			const float top = *std::max_element(strong.begin() + block, strong.begin() + block + kBlock);
			for (int i = block; i < block + kBlock; ++i) {
				const float v = strong[size_t(i)];
				float beside = 0;
				int n = 0;
				for (int k = i - 2; k <= i + 2; ++k)
					if (k != i && k >= 0 && k < kThrees) beside += strong[size_t(k)], ++n;
				// (Two as strong as each other share the light, so that it does not jump from one to the other.)
				want[size_t(i)] = ease(0.015f, 0.05f, v) * ease(0.08f, 0.25f, v / (strongest_ + 1e-6f)) * ease(0.025f, 0.08f, v - beside / float(n)) * ease(0.80f, 0.97f, v / (top + 1e-6f));
			}
		}
		for (size_t i = 0; i < want.size(); ++i) go(last[side][i], want[i], 0.015, 0.35);
	}

	past_[size_t(noted_++ % int(past_.size()))] = {time, lows_(lows[0]) * there(lows[0]), lows_(lows[1]) * there(lows[1])};
	int at = noted_ - 1;
	const int oldest = std::max(0, noted_ - int(past_.size()));
	for (int i = 0; i < kTrail; ++i) {
		const float when = time - 0.02f * float(i);
		while (at > oldest && past_[size_t(at - 1) % past_.size()][0] >= when) --at;
		const auto &b = past_[size_t(at) % past_.size()], &a = past_[size_t(std::max(at - 1, oldest)) % past_.size()];
		const float part = b[0] > a[0] ? std::clamp((when - a[0]) / (b[0] - a[0]), 0.f, 1.f) : 1.f;
		for (int side = 0; side < 2; ++side) trail[side][size_t(i)] = when < a[0] - 0.001f ? 0.f : a[size_t(side + 1)] + (b[size_t(side + 1)] - a[size_t(side + 1)]) * part;
	}
	std::copy(sound.quick().begin(), sound.quick().end(), quick);
	set_keys(sound, dt, anew);
	if (staged) set_stage(sound, dt, anew);
}

void CityLight::set_keys(const SoundPictures& sound, double dt, bool anew) {
	constexpr int notes = SoundPictures::kNotes, low = 36 - SoundPictures::kLowNote, high = 84 - SoundPictures::kLowNote;     // C2 (a kick lies below it) to C6
	constexpr float none = -90;
	std::array<float, notes> db;
	float most = none;
	for (int n = 0; n < notes; ++n) {
		// (3 dB more an octave up, as music falls off.)
		const float amp = stretch_ ? sound.notes()[size_t(n)] : 0.f;
		db[size_t(n)] = amp > 0 ? std::max(none, float(20 * std::log10(amp) + 3 * (n + SoundPictures::kLowNote - 84) / 12.)) : none;
		if (n >= low && n <= high) most = std::max(most, db[size_t(n)]);
	}
	if (anew) loudest_ = none;
	loudest_ = std::max(most, loudest_ - float(4 * dt));
	std::array<float, kKeys> want[2] = {};
	for (int n = low; n <= high; ++n) {
		const float is = db[size_t(n)];
		if (is < std::max(-66.f, loudest_ - 26)) continue;
		// (A drum or a hiss is about as strong at every pitch.)
		float v = std::clamp((is - loudest_ + 26) / 18, 0.f, 1.f) * std::clamp((sound.clear()[size_t(n)] - 11) / 7, 0.f, 1.f);
		// Most likely an overtone of a lower note that is stronger: fainter.
		for (const int k : {12, 19, 24, 28, 31, 34, 36})
			if (n >= k && db[size_t(n - k)] > is) {
				v *= 0.22f;
				break;
			}
		const int note = n + SoundPictures::kLowNote, key = note < kFirstKey ? note % 12 : note >= kFirstKey + kKeys ? 12 + note % 12 : note - kFirstKey;
		const float l = sound.notes(0)[size_t(n)], r = sound.notes(1)[size_t(n)], both = std::max(l, r) + 1e-9f;
		for (int side = 0; side < 2; ++side) {
			// (12 dB weaker than on the other side: not there.)
			const float part = std::clamp(((side ? r : l) / both - 0.25f) / 0.6f, 0.f, 1.f);
			// (The house before the right tower hides the D and D sharp of its lowest floor: those are three floors up.)
			auto& to = want[side][size_t(side && (key == 2 || key == 3) ? key + 12 : key)];
			to = std::max(to, v * part);
		}
	}
	for (int side = 0; side < 2; ++side)
		for (size_t i = 0; i < kKeys; ++i) {
			float& is = keys[side][i];
			is += (want[side][i] - is) * (anew ? 1.f : float(1 - std::exp(-dt / (want[side][i] > is ? 0.015 : 0.16))));
			if (is < 0.004f) is = 0;
		}
}

// (Upright too: 7 % each side, and above and below as much as the numbers need.)
std::array<float, 4> CityLight::plot_of(double wide, double high) {
	const double of = std::min(wide / 1600, high / 900);
	const double side = std::min(std::max(48.0, 0.07 * wide) / wide, 0.2), above = std::min(std::max(22.0, 48 * of) / high, 0.2), below = std::min(std::max(46.0, 84 * of) / high, 0.3);
	return {float(side), float(above), float(1 - 2 * side), float(1 - above - below)};
}

// Each band is a line at its balance, (R - L) / (R + L) of its power, across, as long as it is wide in stereo and never longer for
// being loud. How bright it is goes by one scale all the time: it rises at once, a little more for what is new, and falls in some
// tens of milliseconds, where it was heard last.
void CityLight::set_stage(const SoundPictures& sound, double dt, bool anew) {
	const auto &l = sound.highPower(0), &r = sound.highPower(1);
	constexpr int bands = SoundPictures::kBands;
	const auto before = stage;
	const auto wide = width;
	if (top != sound.top()) top = sound.top(), anew = true;         // (each band is another one then)
	if (anew) stage = free_ = {}, width = free_width_ = {}, off_ = {}, before_ = {}, kept_ = 0;
	if (!stretch_ || int(l.size()) != bands) return;
	const auto soon = [&](double seconds) { return anew ? 1.f : float(1 - std::exp(-dt / seconds)); };
	const auto half = [&](double seconds) { return anew ? 1.f : float(1 - std::exp2(-dt / seconds)); };
	constexpr float floor = -63, room = 44;
	// What each was 32 ms ago: the latest that is at least so old.
	const std::array<float, bands>* was = nullptr;
	double latest = -9;
	for (const Before& b : before_)
		if (b.at >= 0 && b.at <= at_ - 0.032 + 1e-6 && b.at > latest) latest = b.at, was = &b.db;
	std::array<float, bands> now_db;
	for (int b = 0; b < bands; ++b) {
		const size_t i = size_t(b);
		const double p = l[i], q = r[i], octaves = std::log2(20 * std::pow(top / 20, (b + 0.5) / bands) / 1000);
		const float db = now_db[i] = std::max(floor, float(10 * std::log10((p + q) / 2 + 1e-14) + 2 * octaves));
		const float v = std::min((db - floor) / room, 1.f), strong = v * v;
		const float new_by = std::clamp((db - (was ? (*was)[i] : floor) - 3) / 9, 0.f, 1.f);
		const float want = strong < 0.04f ? 0 : std::min(1.f, strong * (1 + 0.3f * new_by));
		auto& is = free_[i];
		if (want > 0) {
			const float to = float((q - p) / (p + q + 1e-14));
			is[0] += (to - is[0]) * (is[1] < 0.01f ? 1.f : half(0.014));
			free_width_[i] = sound.apart()[i];
		}
		is[1] = want > is[1] ? want : is[1] + (want - is[1]) * half(0.038);
		if (want <= 0 && is[1] < 0.01f) is[1] = 0;
	}
	before_[size_t(kept_++) % before_.size()] = {at_, now_db};
	if (!sound.calm()) {
		stage = free_, width = free_width_, off_ = {};
		return;
	}
	// Where that would go off and on too often, what is lit stays so and where it is, almost.
	const double now = sound.clock();
	light_stage(free_, free_width_, float(sound.shape()));
	limit_.shape(sound.shape());
	const bool hold = limit_.holds(now, light_);
	const float gone = 1 - soon(0.2), move = hold ? soon(3) : limit_.nearly(now) ? soon(0.5) : 1;
	for (size_t i = 0; i < free_.size(); ++i) {
		// (Kept: it follows by `part` of the way only. Else what is left of that goes in a fifth of a second.)
		const auto show = [&](float& v, float is, float& off, bool kept, float part) {
			if (kept) v += (is - v) * part, off = v - is;
			else off = std::abs(off) < 0.002f ? 0 : off * gone, v = is + off;
		};
		// (What was dark lights up where it is heard.)
		const bool still = move < 1 && stage[i][1] > 0.05f;
		show(stage[i][0], free_[i][0], off_[0][i], still, move);
		show(width[i], free_width_[i], off_[1][i], still, move);
		const float is = free_[i][1];
		stage[i][1] = std::max(is, stage[i][1] + (is - stage[i][1]) * soon(hold ? 6 : 0.1));
	}
	light_stage(stage, width, float(sound.shape()));
	gate_.shape(sound.shape());
	if (!gate_.lets(now, light_)) stage = before, width = wide;
}

// How bright the picture would be with that (stage.frag, stageshow.frag).
void CityLight::light_stage(const std::array<std::array<float, 2>, SoundPictures::kBands>& lights, const std::array<float, SoundPictures::kBands>& wide_as, float tall) {
	constexpr int bands = SoundPictures::kBands;
	// (The luminance of ink() there, by the pitches it is given for.)
	std::array<float, bands> ink;
	for (int i = 0; i < bands; ++i) {
		constexpr float hz[8] = {20, 70, 180, 450, 1200, 3500, 9000, 24000}, of[8] = {0.363f, 0.391f, 0.545f, 0.777f, 0.781f, 0.606f, 0.315f, 0.321f};
		const float at = 20 * std::pow(float(top) / 20, (float(i) + 0.5f) / bands);
		int k = 0;
		while (k < 6 && at > hz[k + 1]) ++k;
		const float t = std::clamp(std::log(at / hz[k]) / std::log(hz[k + 1] / hz[k]), 0.f, 1.f), e = t * t * (3 - 2 * t);
		ink[size_t(i)] = of[k] + (of[k + 1] - of[k]) * e;
	}
	const auto to_light = [](float v) { return v * v * (0.2f + 0.8f * std::sqrt(v)); };          // (what a grey of that value gives: v^2.2, near enough)
	const auto is = plot_of(1024, 1024 * double(tall));
	// What each band sends into the glow, and how bright its line and its middle are, across.
	static thread_local std::array<std::array<float, kAcross>, bands> source, line, middle;
	const float step = 1376 / is[2] / kAcross;                      // (a part across, in the units of the shader)
	for (int i = 0; i < bands; ++i) {
		const size_t n = size_t(i);
		const float s = lights[n][1];
		if (s < 0.01f) { source[n].fill(0), line[n].fill(0), middle[n].fill(0); continue; }
		const float a = std::pow(s, 0.69f), reach = 26 + 452 * wide_as[n], around = 688 * lights[n][0], body = s * (0.38f + 0.62f * s), core = std::min(1.f, 1.23f * s);
		for (int x = 0; x < kAcross; ++x) {
			const float from = (float(x) - kAcross / 2.f) * step - around, to = from + step;
			const auto covers = [&](float half) { return std::max(0.f, std::min(to, half) - std::max(from, -half)) / step; };
			const float c = covers(32);
			source[n][size_t(x)] = std::max(body * covers(reach), core * c);
			line[n][size_t(x)] = a * covers(reach) * 0.85f;
			middle[n][size_t(x)] = a * covers(20) * (0.5f + 0.5f * s);
		}
	}
	static thread_local std::array<float, kAcross * kDown> near, far, wide_far;
	std::array<int, kDown> from, to;
	for (int y = 0; y < kDown; ++y) {
		const auto band = [&](float down) { return int(std::floor((is[1] + is[3] - down / kDown) / is[3] * bands)); };
		from[size_t(y)] = band(float(y) + 1), to[size_t(y)] = band(float(y));
		for (int x = 0; x < kAcross; ++x) {
			float sum = 0;
			for (int i = std::max(0, from[size_t(y)]); i <= std::min(bands - 1, to[size_t(y)]); ++i) sum += source[size_t(i)][size_t(x)];
			near[size_t(y * kAcross + x)] = sum / float(to[size_t(y)] - from[size_t(y)] + 1);
		}
	}
	for (int y = 0; y < kDown; ++y) for (int x = 0; x < kAcross; ++x) {
		float sum = 0;
		for (int j = std::max(0, y - 2); j <= std::min(kDown - 1, y + 2); ++j) sum += near[size_t(j * kAcross + x)];
		far[size_t(y * kAcross + x)] = sum / 5;
	}
	for (int y = 0; y < kDown; ++y) for (int x = 0; x < kAcross; ++x) {
		float sum = 0;
		for (int i = std::max(0, x - 3); i <= std::min(kAcross - 1, x + 3); ++i) sum += far[size_t(y * kAcross + i)];
		wide_far[size_t(y * kAcross + x)] = sum / 7;
	}
	for (int y = 0; y < kDown; ++y) for (int x = 0; x < kAcross; ++x) {
		const size_t at = size_t(y * kAcross + x);
		const float glow = std::min(1.f, 0.78f * near[at] + 0.86f * wide_far[at]);
		float sum = 0;
		for (int i = std::max(0, from[size_t(y)]); i <= std::min(bands - 1, to[size_t(y)]); ++i) {
			// (A fifth of a band is its line, and in its middle some two fifths its bright core.)
			const float a = line[size_t(i)][size_t(x)], m = middle[size_t(i)][size_t(x)];
			sum += ink[size_t(i)] * (0.8f * to_light(glow) + 0.2f * to_light(std::min(1.f, glow * (1 - a) + a))) + 0.4f * (0.5f + 0.5f * ink[size_t(i)]) * to_light(m);
		}
		light_[at] = sum / float(to[size_t(y)] - from[size_t(y)] + 1);
	}
}
