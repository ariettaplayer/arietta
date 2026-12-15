// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// arietta-measure: runs one of Arietta's own stages on a signal, for tools/measure.py, which makes
// the signals, measures what comes out and draws the graphs. One channel; PCM as raw 64-bit floats
// (little-endian), DSD as raw bytes, the first sample in the most significant bit.
//
//   arietta-measure resample IN_RATE OUT_RATE FILTER IN OUT  (sharp, sharp-minimum, sharp-intermediate,
//                                                            gentle, gentle-minimum, apodizing)
//   arietta-measure to-dsd PCM_RATE DSD_RATE IN OUT [ahead|plain]
//                                                           ("everything as DSD", at its usual level:
//                                                            PCM full scale is the DSD reference level;
//                                                            the modulator that looks ahead, or the
//                                                            plain one, or as the player chooses)
//   arietta-measure from-dsd DSD_RATE standard|steep|wide OUT_RATE IN OUT
//   arietta-measure from-dsd-response DSD_RATE standard|steep|wide OUT_RATE TOP_HZ
//                                       (the whole chain's gain in dB, from 10 Hz to TOP_HZ, a line each)
//
// Every stage runs as the player runs it, with its delay taken out: what comes out is as long as
// what went in, at the new rate.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "engine/dsd_to_pcm.h"
#include "engine/pcm_to_dsd.h"
#include "engine/resampler.h"

using namespace arietta;

namespace {

std::vector<uint8_t> read_all(const char* path) {
	std::ifstream in(path, std::ios::binary);
	return {std::istreambuf_iterator<char>(in), {}};
}

std::vector<double> doubles_of(const std::vector<uint8_t>& bytes) {
	std::vector<double> d(bytes.size() / 8);
	for (size_t i = 0; i < d.size(); ++i) {
		uint64_t u = 0;
		for (int b = 7; b >= 0; --b) u = u << 8 | bytes[i * 8 + (size_t)b];
		std::memcpy(&d[i], &u, 8);
	}
	return d;
}

bool write_doubles(const char* path, const std::vector<double>& d) {
	std::vector<uint8_t> bytes(d.size() * 8);
	for (size_t i = 0; i < d.size(); ++i) {
		uint64_t u;
		std::memcpy(&u, &d[i], 8);
		for (int b = 0; b < 8; ++b) bytes[i * 8 + (size_t)b] = (uint8_t)(u >> (8 * b));
	}
	std::ofstream out(path, std::ios::binary);
	out.write((const char*)bytes.data(), (std::streamsize)bytes.size());
	return (bool)out;
}

int usage() {
	std::fprintf(stderr, "usage: arietta-measure resample IN_RATE OUT_RATE FILTER IN OUT\n"
	                     "       arietta-measure to-dsd PCM_RATE DSD_RATE IN OUT [ahead|plain]\n"
	                     "       arietta-measure from-dsd DSD_RATE FILTER OUT_RATE IN OUT\n"
	                     "       arietta-measure from-dsd-response DSD_RATE FILTER OUT_RATE TOP_HZ\n");
	return 2;
}

}  // namespace

int main(int argc, char** argv) {
	if (argc < 2) return usage();
	const std::string what = argv[1];
	if (what == "resample" && argc == 7) {
		ResampleFilter filter = ResampleFilter::Sharp;
		if (!parse_resample_filter(argv[4], filter)) return usage();
		const auto in_rate = (uint32_t)std::atol(argv[2]), out_rate = (uint32_t)std::atol(argv[3]);
		Resampler r(1, in_rate, out_rate, Resampler::options_for(filter, out_rate > in_rate));
		if (!r.valid()) return std::fprintf(stderr, "no such resampler\n"), 1;
		const std::vector<double> in = doubles_of(read_all(argv[5]));
		std::vector<double> out;
		r.process(in.data(), in.size(), out);
		r.finish(out);
		std::fprintf(stderr, "pass %.1f Hz, stop %.1f Hz\n", r.pass_hz(), r.stop_hz());
		return write_doubles(argv[6], out) ? 0 : 1;
	}
	if (what == "to-dsd" && (argc == 6 || argc == 7)) {
		PcmToDsd::Options options;
		if (argc == 7) options.look_ahead = std::strcmp(argv[6], "ahead") == 0 ? PcmToDsd::LookAhead::Always : PcmToDsd::LookAhead::Never;
		PcmToDsd c(1, (uint32_t)std::atol(argv[2]), (uint32_t)std::atol(argv[3]), options);
		if (!c.valid()) return std::fprintf(stderr, "no such conversion\n"), 1;
		const std::vector<double> in = doubles_of(read_all(argv[4]));
		std::vector<uint8_t> out;
		c.process(in.data(), in.size(), out);
		c.finish(out);
		std::fprintf(stderr, "band %.0f Hz, order %u%s, overloads %llu\n", c.band_hz(), c.design().order, c.looks_ahead() ? " looking ahead" : "", (unsigned long long)c.overloads());
		std::ofstream file(argv[5], std::ios::binary);
		file.write((const char*)out.data(), (std::streamsize)out.size());
		return file ? 0 : 1;
	}
	if (what == "from-dsd" && argc == 7) {
		DsdConversion choice;
		if (!dsd_filter_from(argv[3], choice.filter)) return usage();
		DsdToPcm c(1, (uint32_t)std::atol(argv[2]), DsdToPcm::Options::of(choice, (uint32_t)std::atol(argv[4])));
		if (!c.valid()) return std::fprintf(stderr, "no such conversion\n"), 1;
		const std::vector<uint8_t> in = read_all(argv[5]);
		std::vector<float> out;
		c.process(in.data(), in.size(), out);
		c.finish(out);
		std::fprintf(stderr, "pass %.1f Hz, stop %.1f Hz\n", c.pass_hz(), c.stop_hz());
		return write_doubles(argv[6], std::vector<double>(out.begin(), out.end())) ? 0 : 1;
	}
	if (what == "from-dsd-response" && argc == 6) {
		DsdConversion choice;
		if (!dsd_filter_from(argv[3], choice.filter)) return usage();
		DsdToPcm c(1, (uint32_t)std::atol(argv[2]), DsdToPcm::Options::of(choice, (uint32_t)std::atol(argv[4])));
		if (!c.valid()) return std::fprintf(stderr, "no such conversion\n"), 1;
		const double top = std::atof(argv[5]);
		for (double hz = 10; hz <= top; hz *= 1.005) std::printf("%.3f %.6f\n", hz, c.response_db(hz));
		std::fprintf(stderr, "pass %.1f Hz, stop %.1f Hz\n", c.pass_hz(), c.stop_hz());
		return 0;
	}
	return usage();
}
