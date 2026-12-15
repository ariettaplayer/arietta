// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "cli/terminal.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#ifdef _WIN32
#include <windows.h>

#include <chrono>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>
#else
#include <poll.h>
#include <termios.h>
#include <unistd.h>
#endif

namespace arietta::cli {

#ifdef _WIN32

namespace {
DWORD g_saved_mode = 0;
bool g_raw = false;

void restore() {
	if (g_raw) SetConsoleMode(GetStdHandle(STD_INPUT_HANDLE), g_saved_mode);
	g_raw = false;
}
}  // namespace

// Keys from a pipe that cannot be peeked at (Wine's pipes say "not supported"), or from a file:
// read on a thread of its own, which waits in ReadFile for as long as it takes.
struct PipeReader {
	std::mutex mutex;
	std::condition_variable came;
	std::string data;
	bool ended = false;
};

PipeReader& pipe_reader(HANDLE in) {
	static PipeReader* const reader = [in] {
		auto* r = new PipeReader;     // lives as long as the program: its thread may still wait in ReadFile at the end
		std::thread([r, in] {
			char buffer[256];
			DWORD got = 0;
			while (ReadFile(in, buffer, sizeof buffer, &got, nullptr) && got > 0) {
				std::lock_guard lock(r->mutex);
				r->data.append(buffer, got);
				r->came.notify_all();
			}
			std::lock_guard lock(r->mutex);
			r->ended = true;
			r->came.notify_all();
		}).detach();
		return r;
	}();
	return *reader;
}

void keys_as_typed() { restore(); }

namespace {
UINT g_out_page = 0, g_in_page = 0;

void code_pages_back() {
	std::fflush(stdout);
	std::fflush(stderr);
	if (g_out_page) SetConsoleOutputCP(g_out_page);
	if (g_in_page) SetConsoleCP(g_in_page);
}
}  // namespace

void prepare_console() {
	static bool prepared = false;
	if (prepared) return;
	prepared = true;
	g_out_page = GetConsoleOutputCP();   // 0: no console to write to
	g_in_page = GetConsoleCP();
	if (!g_out_page && !g_in_page) return;
	SetConsoleOutputCP(CP_UTF8);
	SetConsoleCP(CP_UTF8);
	std::atexit(code_pages_back);
}

void keys_as_pressed() {
	const HANDLE in = GetStdHandle(STD_INPUT_HANDLE);
	if (!GetConsoleMode(in, &g_saved_mode)) return;
	SetConsoleMode(in, g_saved_mode & ~(ENABLE_LINE_INPUT | ENABLE_ECHO_INPUT));
	g_raw = true;
	std::atexit(restore);
}

long read_keys(char* to, size_t n, int timeout_ms) {
	const HANDLE in = GetStdHandle(STD_INPUT_HANDLE);
	if (!in || in == INVALID_HANDLE_VALUE) return 0;
	DWORD mode = 0;
	if (!GetConsoleMode(in, &mode)) {
		// A pipe or a file: what is there, or nothing more.
		DWORD there = 0;
		if (!PeekNamedPipe(in, nullptr, 0, nullptr, &there, nullptr)) {
			PipeReader& r = pipe_reader(in);
			std::unique_lock lock(r.mutex);
			r.came.wait_for(lock, std::chrono::milliseconds(timeout_ms), [&] { return !r.data.empty() || r.ended; });
			if (r.data.empty()) return r.ended ? 0 : -1;
			const size_t k = std::min(n, r.data.size());
			std::memcpy(to, r.data.data(), k);
			r.data.erase(0, k);
			return (long)k;
		}
		if (there == 0) {
			Sleep((DWORD)timeout_ms);
			return -1;
		}
		DWORD got = 0;
		if (!ReadFile(in, to, (DWORD)std::min<size_t>(n, there), &got, nullptr) || got == 0) return 0;
		return (long)got;
	}
	if (WaitForSingleObject(in, (DWORD)timeout_ms) != WAIT_OBJECT_0) return -1;
	INPUT_RECORD events[16];
	DWORD count = 0;
	if (!ReadConsoleInputW(in, events, 16, &count)) return 0;
	size_t out = 0;
	const auto put = [&](const char* bytes, size_t k) {
		if (out + k > n) return;
		std::memcpy(to + out, bytes, k);
		out += k;
	};
	for (DWORD i = 0; i < count; ++i) {
		if (events[i].EventType != KEY_EVENT || !events[i].Event.KeyEvent.bKeyDown) continue;
		const KEY_EVENT_RECORD& key = events[i].Event.KeyEvent;
		for (WORD r = 0; r < key.wRepeatCount; ++r) {
			switch (key.wVirtualKeyCode) {
			case VK_UP: put("\x1b[A", 3); continue;
			case VK_DOWN: put("\x1b[B", 3); continue;
			case VK_RIGHT: put("\x1b[C", 3); continue;
			case VK_LEFT: put("\x1b[D", 3); continue;
			}
			const wchar_t c = key.uChar.UnicodeChar;
			if (c > 0 && c < 128) {
				const char b = (char)c;
				put(&b, 1);
			}
		}
	}
	return out ? (long)out : -1;
}

#else

namespace {
termios g_saved_tty{};
bool g_tty_raw = false;

void restore() {
	if (g_tty_raw) tcsetattr(STDIN_FILENO, TCSANOW, &g_saved_tty);
	g_tty_raw = false;
}
}  // namespace

void keys_as_typed() { restore(); }

void prepare_console() {}

void keys_as_pressed() {
	if (!isatty(STDIN_FILENO) || tcgetattr(STDIN_FILENO, &g_saved_tty) != 0) return;
	termios t = g_saved_tty;
	t.c_lflag &= ~(ICANON | ECHO);
	t.c_cc[VMIN] = 0;
	t.c_cc[VTIME] = 0;
	tcsetattr(STDIN_FILENO, TCSANOW, &t);
	g_tty_raw = true;
	std::atexit(restore);
}

long read_keys(char* to, size_t n, int timeout_ms) {
	pollfd pfd{STDIN_FILENO, POLLIN, 0};
	if (poll(&pfd, 1, timeout_ms) <= 0) return -1;
	const ssize_t got = read(STDIN_FILENO, to, n);
	if (got < 0 && (errno == EINTR || errno == EAGAIN)) return -1;
	// End of input (started from a script or a launcher, stdin closed): there will be no keys.
	// poll() reports such an input as always readable.
	return got <= 0 ? 0 : (long)got;
}

#endif

}  // namespace arietta::cli
