// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// file_swap.h on Windows. What differs from POSIX:
//   - "In one step" is MoveFileExW with MOVEFILE_REPLACE_EXISTING (a rename on the disk, as
//     on POSIX), and MOVEFILE_WRITE_THROUGH brings it to the disk before it returns: a folder
//     cannot be flushed by itself there.
//   - A program that has the old file open without letting others delete it (many do) keeps
//     the name from being given to another file: the step then fails and says so, and the
//     file stays as it was.
//   - What the copy brings along: CopyFileW takes the file's attributes and its streams (a
//     file's "came from the internet" mark is one); its access list is copied as well, and its
//     owner where Windows lets this user set one. Who may do what with a file is said by the
//     access list there, so a file whose owner cannot be carried over is written all the same.
#include "library/file_swap.h"

#include <windows.h>
#include <aclapi.h>

#include <filesystem>
#include <string>

#include "engine/windows_text.h"

namespace arietta {

namespace {

void say(std::string* problem, const std::string& what) {
	if (problem) *problem = what;
}

std::string last_error() { return windows::error_text(GetLastError()); }

// Whether this user may do `wanted` to the file or folder, by its access list.
bool allowed(const std::string& path, DWORD wanted) {
	PSECURITY_DESCRIPTOR descriptor = nullptr;
	if (GetNamedSecurityInfoW(windows::wide(path).c_str(), SE_FILE_OBJECT, OWNER_SECURITY_INFORMATION | GROUP_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION,
	                          nullptr, nullptr, nullptr, nullptr, &descriptor) != ERROR_SUCCESS)
		return false;
	bool yes = false;
	HANDLE process = nullptr, token = nullptr;
	if (OpenProcessToken(GetCurrentProcess(), TOKEN_DUPLICATE | TOKEN_QUERY, &process)) {
		if (DuplicateToken(process, SecurityImpersonation, &token)) {
			GENERIC_MAPPING mapping{FILE_GENERIC_READ, FILE_GENERIC_WRITE, FILE_GENERIC_EXECUTE, FILE_ALL_ACCESS};
			DWORD mask = wanted;
			MapGenericMask(&mask, &mapping);
			PRIVILEGE_SET privileges{};
			DWORD privileges_size = sizeof privileges, granted = 0;
			BOOL status = FALSE;
			yes = AccessCheck(descriptor, token, mask, &mapping, &privileges, &privileges_size, &granted, &status) && status;
			CloseHandle(token);
		}
		CloseHandle(process);
	}
	LocalFree(descriptor);
	return yes;
}

// Whether the system opens the file or folder for `wanted`; nothing in it changes by that. Where the
// access list says no this decides: the list of a file on a server names the server's own accounts,
// which this computer's sign-in does not hold, and the server goes by the account signed in there.
// (Another program that has it open without sharing is asked about only once the rights were enough.)
bool opens_for(const std::string& path, DWORD wanted) {
	const HANDLE file = CreateFileW(windows::wide(path).c_str(), wanted, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
	                                FILE_FLAG_BACKUP_SEMANTICS, nullptr);
	if (file == INVALID_HANDLE_VALUE) return GetLastError() == ERROR_SHARING_VIOLATION;
	CloseHandle(file);
	return true;
}

}  // namespace

bool copy_with_everything(const std::string& from, const std::string& to, std::string* problem) {
	const std::wstring source = windows::wide(from);
	std::wstring target = windows::wide(to);
	WIN32_FILE_ATTRIBUTE_DATA was{};
	if (!GetFileAttributesExW(source.c_str(), GetFileExInfoStandard, &was)) {
		say(problem, "it cannot be looked at: " + last_error());
		return false;
	}
	std::error_code ec;
	std::filesystem::remove(std::filesystem::path(target), ec);
	if (!CopyFileW(source.c_str(), target.c_str(), FALSE)) {
		say(problem, "a copy could not be made beside it: " + last_error());
		DeleteFileW(target.c_str());
		return false;
	}
	WIN32_FILE_ATTRIBUTE_DATA is{};
	if (!GetFileAttributesExW(target.c_str(), GetFileExInfoStandard, &is) || is.nFileSizeHigh != was.nFileSizeHigh || is.nFileSizeLow != was.nFileSizeLow) {
		say(problem, "the copy made beside it is not as long as the file");
		DeleteFileW(target.c_str());
		return false;
	}
	// A copy that is read-only could not be written into.
	if (is.dwFileAttributes & FILE_ATTRIBUTE_READONLY) SetFileAttributesW(target.c_str(), is.dwFileAttributes & ~FILE_ATTRIBUTE_READONLY);
	// Who may do what with it: the file's access list (what it has from its folder stays its
	// folder's), and its owner where that may be set.
	PSID owner = nullptr;
	PACL access = nullptr;
	PSECURITY_DESCRIPTOR descriptor = nullptr;
	if (GetNamedSecurityInfoW(source.c_str(), SE_FILE_OBJECT, OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION, &owner, nullptr, &access, nullptr,
	                          &descriptor) == ERROR_SUCCESS) {
		SECURITY_DESCRIPTOR_CONTROL control = 0;
		DWORD revision = 0;
		GetSecurityDescriptorControl(descriptor, &control, &revision);
		const SECURITY_INFORMATION which = DACL_SECURITY_INFORMATION | ((control & SE_DACL_PROTECTED) ? PROTECTED_DACL_SECURITY_INFORMATION : UNPROTECTED_DACL_SECURITY_INFORMATION);
		SetNamedSecurityInfoW(target.data(), SE_FILE_OBJECT, which, nullptr, nullptr, access, nullptr);
		SetNamedSecurityInfoW(target.data(), SE_FILE_OBJECT, OWNER_SECURITY_INFORMATION, owner, nullptr, nullptr, nullptr);
		LocalFree(descriptor);
	}
	return true;
}

bool flush_to_disk(const std::string& path) {
	const HANDLE file = CreateFileW(windows::wide(path).c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
	                                FILE_ATTRIBUTE_NORMAL, nullptr);
	if (file == INVALID_HANDLE_VALUE) return false;
	const bool ok = FlushFileBuffers(file);
	CloseHandle(file);
	return ok;
}

bool take_place(const std::string& copy, const std::string& path, std::string* problem) {
	if (!MoveFileExW(windows::wide(copy).c_str(), windows::wide(path).c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
		const DWORD code = GetLastError();
		say(problem, code == ERROR_SHARING_VIOLATION || code == ERROR_ACCESS_DENIED
		                 ? "the new file could not take the old one's place: another program has it open, or it may not be replaced (" + windows::error_text(code) + ")"
		                 : "the new file could not take the old one's place: " + windows::error_text(code));
		return false;
	}
	return true;
}

bool mark_of(const std::string& path, FileMark& mark) {
	const HANDLE file = CreateFileW(windows::wide(path).c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
	                                OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
	if (file == INVALID_HANDLE_VALUE) return false;
	BY_HANDLE_FILE_INFORMATION info{};
	const bool ok = GetFileInformationByHandle(file, &info) && !(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY);
	CloseHandle(file);
	if (!ok) return false;
	mark.id = ((uint64_t)info.nFileIndexHigh << 32 | info.nFileIndexLow) ^ ((uint64_t)info.dwVolumeSerialNumber << 48);
	mark.size = (uint64_t)info.nFileSizeHigh << 32 | info.nFileSizeLow;
	mark.written = (int64_t)((uint64_t)info.ftLastWriteTime.dwHighDateTime << 32 | info.ftLastWriteTime.dwLowDateTime);
	mark.names = info.nNumberOfLinks;
	return true;
}

bool may_be_written(const std::string& path) {
	const DWORD attributes = GetFileAttributesW(windows::wide(path).c_str());
	if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_READONLY)) return false;
	return allowed(path, FILE_WRITE_DATA) || opens_for(path, GENERIC_WRITE);
}

bool folder_takes_files(const std::string& folder) {
	const std::string here = folder.empty() ? "." : folder;
	return allowed(here, FILE_ADD_FILE) || opens_for(here, FILE_ADD_FILE);
}

}  // namespace arietta
