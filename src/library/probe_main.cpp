// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// arietta-probe: the helper the library's scanner runs to read files (see probe.h), and, started
// with --game-music, the one that runs the emulator of a game's music (game_music.h).
//
// It takes questions on its input (a file's name, or what probe.h makes for other work) and gives
// an answer for each on its output, both as a length (four bytes, lowest first) followed by that
// many bytes. It ends when its input ends. Nothing a file
// holds can harm more than this process: if it dies, the scanner notes the file and starts another.
// And it is confined before it reads anything (confine.h): no network, no programs, and no file
// written but where it was told it may: started with --writes (for the tag writer and the
// converter), its first message names those folders; otherwise nowhere.
#ifdef _WIN32
#include <windows.h>
#include <fcntl.h>
#include <io.h>
#else
#include <unistd.h>
#endif

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "engine/confine.h"
#include "engine/game_music.h"
#include "library/probe.h"

namespace {

bool read_exactly(void* to, size_t bytes) { return std::fread(to, 1, bytes, stdin) == bytes; }

}  // namespace

int main(int argc, char** argv) {
#ifdef _WIN32
	// Questions and answers are bytes: no line ends made into others on the way.
	_setmode(_fileno(stdin), _O_BINARY);
	_setmode(_fileno(stdout), _O_BINARY);
#endif
	const std::string first = argc == 2 ? argv[1] : "";
	const bool writes = first == "--writes";
	std::vector<std::string> write_in;
	if (writes) {
		unsigned char head[4];
		if (!read_exactly(head, 4)) return 0;
		const uint32_t length = head[0] | (uint32_t)head[1] << 8 | (uint32_t)head[2] << 16 | (uint32_t)head[3] << 24;
		if (length == 0 || length > (16u << 20)) return 2;
		std::string where(length, '\0');
		if (!read_exactly(where.data(), length) || where[0] != '\x06') return 2;
		for (size_t at = 1, end; at < where.size(); at = end + 1) {
			end = where.find('\0', at);
			if (end == std::string::npos) return 2;
			if (end > at) write_in.push_back(where.substr(at, end - at));
		}
	}
	arietta::confine_helper(write_in);
	if (first == "--game-music") return arietta::game_music_helper(stdin, stdout);
	// With a file's name: what would be read from it, for people.
	if (argc == 2 && !writes) {
		const arietta::FileRecord record = arietta::probe_file(argv[1]);
		if (!record.problem.empty()) std::printf("problem: %s\n", record.problem.c_str());
		for (const arietta::TrackRecord& t : record.tracks) {
			std::printf("%s%s  %s - %s  [%s]  %.1f s  %s %d Hz %d ch\n", t.subtrack >= 0 ? ("#" + std::to_string(t.subtrack + 1) + " ").c_str() : "",
			            t.alternate ? "(other form)" : "", t.tags.artist_text().c_str(), t.tags.title.c_str(), t.tags.album.c_str(), t.audio.seconds,
			            t.audio.format.c_str(), t.audio.rate, t.audio.channels);
		}
		return record.problem.empty() ? 0 : 1;
	}
	bool lowered = false;
	for (;;) {
		unsigned char head[4];
		if (!read_exactly(head, 4)) return 0;
		const uint32_t length = head[0] | (uint32_t)head[1] << 8 | (uint32_t)head[2] << 16 | (uint32_t)head[3] << 24;
		if (length == 0 || length > 65536) return 2;
		std::string path(length, '\0');
		if (!read_exactly(path.data(), length)) return 2;
		// Measuring loudness is long work for the processor: it yields to everything else
		// (the music that plays, the window), from the first such question on.
		if (!path.empty() && path[0] == '\x01' && !lowered) {
			lowered = true;
#ifdef _WIN32
			SetPriorityClass(GetCurrentProcess(), BELOW_NORMAL_PRIORITY_CLASS);
#else
			if (nice(10) == -1) {
				// Then at the usual priority.
			}
#endif
		}
		const std::string answer = arietta::answer_question(path);
		const auto size = (uint32_t)answer.size();
		const unsigned char out[4] = {(unsigned char)size, (unsigned char)(size >> 8), (unsigned char)(size >> 16), (unsigned char)(size >> 24)};
		if (std::fwrite(out, 1, 4, stdout) != 4 || std::fwrite(answer.data(), 1, answer.size(), stdout) != answer.size() || std::fflush(stdout) != 0) return 3;
	}
}
