// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// helper_process.h on Windows: two anonymous pipes are the helper's input and output. A pipe of
// that kind cannot be waited on together with others, so a thread per helper reads its output
// as it comes and tells everyone who waits.
#include "engine/helper_process.h"

#include <windows.h>

#include <algorithm>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <thread>

#include "engine/windows_text.h"

namespace arietta {

namespace {

// One lock and one signal for all helpers: whoever waits for any of them is woken by each.
std::mutex& lock() {
	static std::mutex m;
	return m;
}
std::condition_variable& signal() {
	static std::condition_variable c;
	return c;
}

}  // namespace

struct HelperProcess::Impl {
	HANDLE process = nullptr;
	HANDLE input = nullptr;        // our end of its input
	HANDLE output = nullptr;       // our end of its output
	std::thread reader;
	std::string came;              // under lock(): what it wrote; from `front` on not taken yet
	size_t front = 0;
	bool gone = true;              // under lock(): its output has ended
	bool stopping = false;         // under lock(): stop() runs, the reader reads on without keeping
};

namespace {
// What the reader holds before it waits for some of it to be taken: then the helper waits in its
// write, as a socket's buffer makes it wait on other systems.
constexpr size_t kMostHeld = 1 << 20;
}  // namespace

HelperProcess::HelperProcess() : impl_(std::make_unique<Impl>()) {}
HelperProcess::~HelperProcess() {
	if (impl_) stop(true);
}
HelperProcess::HelperProcess(HelperProcess&&) noexcept = default;
HelperProcess& HelperProcess::operator=(HelperProcess&&) noexcept = default;

namespace {

// One argument as a Windows program's start-up code takes it apart again (the rules of
// CommandLineToArgvW): quoted, with the backslashes before a quote doubled.
std::wstring quoted(const std::wstring& a) {
	std::wstring out = L"\"";
	size_t slashes = 0;
	for (const wchar_t c : a) {
		if (c == L'\\') {
			++slashes;
			continue;
		}
		out.append(c == L'"' ? slashes * 2 + 1 : slashes, L'\\');
		slashes = 0;
		out += c;
	}
	out.append(slashes * 2, L'\\');
	return out + L"\"";
}

}  // namespace

bool HelperProcess::start(const std::string& program, const std::vector<std::string>& arguments) {
	stop(true);
	SECURITY_ATTRIBUTES inherit{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
	HANDLE in_read = nullptr, in_write = nullptr, out_read = nullptr, out_write = nullptr;
	if (!CreatePipe(&in_read, &in_write, &inherit, 0)) return false;
	if (!CreatePipe(&out_read, &out_write, &inherit, 0)) {
		CloseHandle(in_read);
		CloseHandle(in_write);
		return false;
	}
	// Our ends stay here.
	SetHandleInformation(in_write, HANDLE_FLAG_INHERIT, 0);
	SetHandleInformation(out_read, HANDLE_FLAG_INHERIT, 0);
	HANDLE nothing = CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit, OPEN_EXISTING, 0, nullptr);
	const auto close_all = [&] {
		for (HANDLE h : {in_read, in_write, out_read, out_write, nothing})
			if (h && h != INVALID_HANDLE_VALUE) CloseHandle(h);
	};

	// Only these three are handed to the helper, whatever else this program has open that
	// could be inherited (another helper's pipes, started by another thread at the same moment).
	HANDLE handed[3] = {in_read, out_write, nothing};
	SIZE_T size = 0;
	InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
	std::string attributes_memory(size, '\0');
	auto* attributes = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attributes_memory.data());
	if (!InitializeProcThreadAttributeList(attributes, 1, 0, &size) ||
	    !UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, handed, sizeof handed, nullptr, nullptr)) {
		close_all();
		return false;
	}
	STARTUPINFOEXW startup{};
	startup.StartupInfo.cb = sizeof startup;
	startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
	startup.StartupInfo.hStdInput = in_read;
	startup.StartupInfo.hStdOutput = out_write;
	startup.StartupInfo.hStdError = nothing;
	startup.lpAttributeList = attributes;
	std::wstring line = quoted(windows::wide(program));
	for (const std::string& a : arguments) line += L" " + quoted(windows::wide(a));
	PROCESS_INFORMATION started{};
	const BOOL ok = CreateProcessW(nullptr, line.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT, nullptr, nullptr,
	                               &startup.StartupInfo, &started);
	DeleteProcThreadAttributeList(attributes);
	// The helper's ends are its own now (or nobody's).
	CloseHandle(in_read);
	CloseHandle(out_write);
	CloseHandle(nothing);
	if (!ok) {
		CloseHandle(in_write);
		CloseHandle(out_read);
		return false;
	}
	CloseHandle(started.hThread);
	impl_->process = started.hProcess;
	impl_->input = in_write;
	impl_->output = out_read;
	{
		std::lock_guard<std::mutex> hold(lock());
		impl_->came.clear();
		impl_->front = 0;
		impl_->gone = false;
		impl_->stopping = false;
	}
	Impl* self = impl_.get();
	impl_->reader = std::thread([self] {
		char buffer[65536];
		for (;;) {
			DWORD got = 0;
			const BOOL read = ReadFile(self->output, buffer, sizeof buffer, &got, nullptr);
			std::unique_lock<std::mutex> hold(lock());
			if (!read || got == 0) {
				self->gone = true;
				signal().notify_all();
				return;
			}
			if (self->stopping) continue;
			self->came.append(buffer, got);
			signal().notify_all();
			signal().wait(hold, [self] { return self->came.size() - self->front < kMostHeld || self->stopping; });
		}
	});
	return true;
}

bool HelperProcess::running() const { return impl_->process != nullptr; }

bool HelperProcess::send(const void* data, size_t size) {
	const char* at = static_cast<const char*>(data);
	while (size > 0) {
		DWORD sent = 0;
		if (!impl_->input || !WriteFile(impl_->input, at, (DWORD)std::min<size_t>(size, 1u << 20), &sent, nullptr) || sent == 0) return false;
		at += sent;
		size -= sent;
	}
	return true;
}

long HelperProcess::take(char* to, size_t n) {
	std::lock_guard<std::mutex> hold(lock());
	Impl& i = *impl_;
	if (i.front < i.came.size()) {
		const size_t k = std::min(n, i.came.size() - i.front);
		std::memcpy(to, i.came.data() + i.front, k);
		i.front += k;
		// What was taken is let go of now and then, not at every take (which moved all the rest).
		if (i.front == i.came.size()) {
			i.came.clear();
			i.front = 0;
		} else if (i.front >= kMostHeld / 2) {
			i.came.erase(0, i.front);
			i.front = 0;
		}
		signal().notify_all();
		return (long)k;
	}
	return i.gone ? 0 : -1;
}

size_t HelperProcess::waiting() const {
	std::lock_guard<std::mutex> hold(lock());
	return impl_->came.size() - impl_->front;
}

void HelperProcess::stop(bool kill_it) {
	{
		std::lock_guard<std::mutex> hold(lock());
		impl_->stopping = true;   // the reader goes on reading, so a helper in its write can end
		signal().notify_all();
	}
	if (impl_->input) CloseHandle(impl_->input);      // a helper at rest ends when its input does
	impl_->input = nullptr;
	if (impl_->process) {
		// A helper at rest ends when its input does; one that has not within two seconds is ended.
		if (kill_it || WaitForSingleObject(impl_->process, 2000) != WAIT_OBJECT_0) TerminateProcess(impl_->process, 1);
		WaitForSingleObject(impl_->process, INFINITE);
		CloseHandle(impl_->process);
		impl_->process = nullptr;
	}
	// The helper is gone, so its end of the pipe is closed and the reader comes to the end.
	if (impl_->reader.joinable()) impl_->reader.join();
	if (impl_->output) CloseHandle(impl_->output);
	impl_->output = nullptr;
	std::lock_guard<std::mutex> hold(lock());
	impl_->came.clear();
	impl_->front = 0;
	impl_->gone = true;
}

void HelperProcess::wait_any(const std::vector<HelperProcess*>& helpers, int timeout_ms) {
	std::unique_lock<std::mutex> hold(lock());
	signal().wait_for(hold, std::chrono::milliseconds(timeout_ms), [&] {
		for (const HelperProcess* h : helpers)
			if (h->impl_->process && (h->impl_->front < h->impl_->came.size() || h->impl_->gone)) return true;
		return false;
	});
}

std::string own_program_path() {
	std::wstring path(MAX_PATH, L'\0');
	for (;;) {
		const DWORD n = GetModuleFileNameW(nullptr, path.data(), (DWORD)path.size());
		if (n == 0) return {};
		if (n < path.size()) {
			path.resize(n);
			return windows::narrow(path);
		}
		path.resize(path.size() * 2);
	}
}

}  // namespace arietta
