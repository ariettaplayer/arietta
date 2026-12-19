// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "library/file_signature.h"

#include "engine/file_seek.h"
#include "engine/sha256.h"

#include <cstdint>
#include <cstdio>
#include <vector>

namespace arietta {

namespace {

constexpr int64_t kEnds = 64 * 1024;   // left out at either end, where tags are kept
constexpr int64_t kPiece = 4096;
constexpr int kPieces = 16;

int64_t size_of(std::FILE* f) {
#ifdef _WIN32
	if (_fseeki64(f, 0, SEEK_END) != 0) return -1;
	return _ftelli64(f);
#else
	if (fseeko(f, 0, SEEK_END) != 0) return -1;
	return ftello(f);
#endif
}

}  // namespace

std::string file_signature(const std::string& path) {
	std::FILE* f = std::fopen(path.c_str(), "rb");
	if (!f) return {};
	struct Closer {
		std::FILE* f;
		~Closer() { std::fclose(f); }
	} closer{f};
	const int64_t size = size_of(f);
	if (size < 0) return {};
	Sha256 digest;
	digest.add("Arietta file signature 1\n" + std::to_string(size) + "\n");
	std::vector<char> buffer;
	const auto take = [&](int64_t at, int64_t bytes) {
		buffer.resize((size_t)bytes);
		if (!seek_to(f, (uint64_t)at) || std::fread(buffer.data(), 1, buffer.size(), f) != buffer.size()) return false;
		digest.add(buffer.data(), buffer.size());
		return true;
	};
	bool ok = true;
	if (size < 3 * kEnds) {
		ok = take(0, size);
	} else {
		const int64_t from = kEnds, to = size - kEnds;
		if (to - from <= 4 * kPieces * kPiece) {
			ok = take(from, to - from);
		} else {
			for (int i = 0; i < kPieces && ok; ++i) ok = take(from + (to - from - kPiece) * i / (kPieces - 1), kPiece);
		}
	}
	if (!ok) return {};
	const Digest d = digest.done();
	return "s1:" + hex(d.data(), 16);
}

}  // namespace arietta
