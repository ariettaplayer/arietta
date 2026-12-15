// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// A stand-in for arietta-probe that misbehaves on demand, for the tests of the scanner: it speaks
// the helper's language, and what it does with a file depends on the file's name.
//   ...crash...     dies in the middle of the file
//   ...hang...      never answers
//   ...nonsense...  answers with bytes that are no record
//   ...flood...     writes for ever without being asked again
// Every other file is read as the real helper reads it.
#ifdef _WIN32
#include <windows.h>
#include <fcntl.h>
#include <io.h>
#else
#include <signal.h>
#include <unistd.h>
#endif

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>

#include "library/probe.h"

int main(int argc, char** argv) {
#ifdef _WIN32
	_setmode(_fileno(stdin), _O_BINARY);
	_setmode(_fileno(stdout), _O_BINARY);
#endif
	// A helper that writes is told first where it may (probe_main.cpp), which goes unanswered: the
	// stand-in takes that message and is not confined (the real helper's confinement is tested by
	// itself, Confine.*).
	if (argc == 2 && std::string(argv[1]) == "--writes") {
		unsigned char head[4];
		if (std::fread(head, 1, 4, stdin) != 4) return 0;
		const uint32_t length = head[0] | (uint32_t)head[1] << 8 | (uint32_t)head[2] << 16 | (uint32_t)head[3] << 24;
		std::string where(length, '\0');
		if (std::fread(where.data(), 1, length, stdin) != length || where.empty() || where[0] != '\x06') return 2;
	}
	for (;;) {
		unsigned char head[4];
		if (std::fread(head, 1, 4, stdin) != 4) return 0;
		const uint32_t length = head[0] | (uint32_t)head[1] << 8 | (uint32_t)head[2] << 16 | (uint32_t)head[3] << 24;
		std::string path(length, '\0');
		if (std::fread(path.data(), 1, length, stdin) != length) return 2;
		// Gone at once, as by a fault, but without the picture of its memory that a system keeps
		// of a program that aborts: writing that can take longer than the scanner waits for a
		// file, and the test then sees "took too long" instead of a crash (it did, four times in
		// six, on a night when many of these had been written). It also keeps the test's
		// crashes out of the machine's record of real ones.
#ifdef _WIN32
		if (path.find("crash") != std::string::npos) TerminateProcess(GetCurrentProcess(), 9);
		if (path.find("hang") != std::string::npos) Sleep(INFINITE);
#else
		if (path.find("crash") != std::string::npos) ::kill(::getpid(), SIGKILL);
		if (path.find("hang") != std::string::npos)
			for (;;) pause();
#endif
		if (path.find("flood") != std::string::npos) {
			const std::string block(1 << 16, 'x');
			for (;;)
				if (std::fwrite(block.data(), 1, block.size(), stdout) != block.size()) return 3;
		}
		std::string answer = arietta::answer_question(path);
		if (path.find("nonsense") != std::string::npos) answer = "this is not a record at all";
		const auto size = (uint32_t)answer.size();
		const unsigned char out[4] = {(unsigned char)size, (unsigned char)(size >> 8), (unsigned char)(size >> 16), (unsigned char)(size >> 24)};
		std::fwrite(out, 1, 4, stdout);
		std::fwrite(answer.data(), 1, answer.size(), stdout);
		std::fflush(stdout);
	}
}
