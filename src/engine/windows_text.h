// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Windows only: Arietta's text is UTF-8; Windows' own functions take and give UTF-16. These
// convert, and say what a Windows error number means.
#ifdef _WIN32
#include <windows.h>

#include <string>

namespace arietta::windows {

inline std::wstring wide(const std::string& text) {
	if (text.empty()) return {};
	const int n = MultiByteToWideChar(CP_UTF8, 0, text.data(), (int)text.size(), nullptr, 0);
	std::wstring out((size_t)n, L'\0');
	MultiByteToWideChar(CP_UTF8, 0, text.data(), (int)text.size(), out.data(), n);
	return out;
}

inline std::string narrow(const wchar_t* text, int length = -1) {
	if (!text || length == 0) return {};
	const int n = WideCharToMultiByte(CP_UTF8, 0, text, length, nullptr, 0, nullptr, nullptr);
	std::string out((size_t)n, '\0');
	WideCharToMultiByte(CP_UTF8, 0, text, length, out.data(), n, nullptr, nullptr);
	if (length < 0 && !out.empty() && out.back() == '\0') out.pop_back();
	return out;
}

inline std::string narrow(const std::wstring& text) { return narrow(text.data(), (int)text.size()); }

// The system's words for an error number (GetLastError, WSAGetLastError, an HRESULT).
inline std::string error_text(unsigned long code) {
	wchar_t* words = nullptr;
	const DWORD n = FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, code,
	                               0, (LPWSTR)&words, 0, nullptr);
	std::string out = n ? narrow(words, (int)n) : std::string();
	if (words) LocalFree(words);
	while (!out.empty() && (out.back() == '\n' || out.back() == '\r' || out.back() == ' ' || out.back() == '.')) out.pop_back();
	if (out.empty()) out = "error " + std::to_string(code);
	return out;
}

}  // namespace arietta::windows
#endif
