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
#include "engine/file_swap.h"

#include <windows.h>
#include <aclapi.h>
#include <fcntl.h>
#include <io.h>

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

// A file opened for reading and writing as it is under this name, and not one a link there leads to. `how`:
// CREATE_NEW or OPEN_EXISTING. (Shared, so that it can be read by its name meanwhile; but neither removed
// nor given another name by anybody.)
std::FILE* open_file(const std::wstring& name, DWORD how, DWORD share = FILE_SHARE_READ | FILE_SHARE_WRITE) {
	const HANDLE h = CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, share, nullptr, how, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
	if (h == INVALID_HANDLE_VALUE) return nullptr;
	FILE_ATTRIBUTE_TAG_INFO is{};
	if (GetFileInformationByHandleEx(h, FileAttributeTagInfo, &is, sizeof is) && (is.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) &&
	    (is.ReparseTag == IO_REPARSE_TAG_SYMLINK || is.ReparseTag == IO_REPARSE_TAG_MOUNT_POINT)) {
		CloseHandle(h);
		SetLastError(ERROR_CANT_ACCESS_FILE);
		return nullptr;
	}
	const int fd = _open_osfhandle((intptr_t)h, _O_RDWR | _O_BINARY);
	if (fd < 0) {
		CloseHandle(h);
		SetLastError(ERROR_TOO_MANY_OPEN_FILES);
		return nullptr;
	}
	std::FILE* f = _fdopen(fd, "r+b");
	if (!f) _close(fd);
	return f;
}

HANDLE handle_of(std::FILE* file) { return (HANDLE)_get_osfhandle(_fileno(file)); }

bool put_mark(HANDLE file, FileMark& mark) {
	BY_HANDLE_FILE_INFORMATION info{};
	if (!GetFileInformationByHandle(file, &info) || (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) return false;
	mark.id = ((uint64_t)info.nFileIndexHigh << 32 | info.nFileIndexLow) ^ ((uint64_t)info.dwVolumeSerialNumber << 48);
	mark.size = (uint64_t)info.nFileSizeHigh << 32 | info.nFileSizeLow;
	mark.written = (int64_t)((uint64_t)info.ftLastWriteTime.dwHighDateTime << 32 | info.ftLastWriteTime.dwLowDateTime);
	mark.changed = mark.written;
	if (FILE_BASIC_INFO times{}; GetFileInformationByHandleEx(file, FileBasicInfo, &times, sizeof times) && times.ChangeTime.QuadPart != 0) mark.changed = times.ChangeTime.QuadPart;
	mark.names = info.nNumberOfLinks;
	return true;
}

}  // namespace

std::unique_ptr<WorkingFile> WorkingFile::make(const std::string& name, std::string* problem, bool) {   // (what lies in a user's own folder is theirs alone here)
	const int refused = file_step("make", name);
	if (refused != 0) SetLastError(ERROR_DISK_FULL);
	std::FILE* f = refused != 0 ? nullptr : open_file(windows::wide(name), CREATE_NEW);
	if (f) return std::unique_ptr<WorkingFile>(new WorkingFile(name, f));
	say(problem, "the file could not be made: " + last_error());
	return nullptr;
}

std::unique_ptr<WorkingFile> WorkingFile::copy(const std::string& from, const std::string& name, std::string* problem) {
	const std::wstring source = windows::wide(from);
	std::wstring target = windows::wide(name);
	WIN32_FILE_ATTRIBUTE_DATA was{};
	if (!GetFileAttributesExW(source.c_str(), GetFileExInfoStandard, &was)) {
		say(problem, "it cannot be looked at: " + last_error());
		return nullptr;
	}
	if (!CopyFileW(source.c_str(), target.c_str(), TRUE)) {      // (only where nothing has the name; what it did not finish it removes)
		say(problem, "a copy could not be made beside it: " + last_error());
		return nullptr;
	}
	// A copy that is read-only could not be written into.
	WIN32_FILE_ATTRIBUTE_DATA is{};
	const bool seen = GetFileAttributesExW(target.c_str(), GetFileExInfoStandard, &is);
	if (seen && (is.dwFileAttributes & FILE_ATTRIBUTE_READONLY)) SetFileAttributesW(target.c_str(), is.dwFileAttributes & ~FILE_ATTRIBUTE_READONLY);
	// (A virus scanner may have it open for a moment.)
	std::FILE* f = nullptr;
	for (int tries = 0; !f && tries < 20; ++tries) {
		if (tries > 0) Sleep(50);
		f = open_file(target, OPEN_EXISTING);
	}
	if (!f) {
		say(problem, "a copy could not be made beside it: " + last_error());
		return nullptr;                        // (what is under that name may be another's by now: clear_left_copies)
	}
	std::unique_ptr<WorkingFile> made(new WorkingFile(name, f));
	// The copy was closed and opened again by its name: is this the copy?
	if (const std::string sum = sum_of(f); sum.empty() || sum != sum_of(from)) {
		say(problem, "it changed while it was copied, or another program is at work on the copy");
		made->leave();
		return nullptr;
	}
	if (FileMark mark; !made->mark(mark) || mark.size != ((uint64_t)was.nFileSizeHigh << 32 | was.nFileSizeLow)) {
		say(problem, "the copy made beside it is not as long as the file");
		return nullptr;
	}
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
	return made;
}

bool WorkingFile::in_place() const {
	FileMark is, there;
	if (!file_ || !put_mark(handle_of(file_), is)) return false;
	const HANDLE h = CreateFileW(windows::wide(name_).c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
	if (h == INVALID_HANDLE_VALUE) return false;
	const bool same = put_mark(h, there) && there.id == is.id;
	CloseHandle(h);
	return same;
}

bool WorkingFile::mark(FileMark& mark) const { return file_ && put_mark(handle_of(file_), mark); }

bool WorkingFile::flush() { return file_step("flush", name_) == 0 && file_ && std::fflush(file_) == 0 && FlushFileBuffers(handle_of(file_)); }

std::unique_ptr<LockedFile> LockedFile::open(const std::string& path, bool& busy, std::string* problem) {
	busy = false;
	const int refused = file_step("lock", path);
	if (refused != 0) SetLastError(ERROR_WRITE_PROTECT);
	if (std::FILE* f = refused != 0 ? nullptr : open_file(windows::wide(path), OPEN_ALWAYS, 0)) return std::unique_ptr<LockedFile>(new LockedFile(path, f));
	const DWORD error = GetLastError();
	busy = error == ERROR_SHARING_VIOLATION;
	say(problem, windows::error_text(error));
	return nullptr;
}

bool LockedFile::flush() { return file_step("flush", path_) == 0 && file_ && std::fflush(file_) == 0 && FlushFileBuffers(handle_of(file_)); }

void LockedFile::remove() {
	if (!file_) return;
	const bool empty = cut_to(file_, 0);
	std::fclose(file_);
	file_ = nullptr;
	if (empty) remove_file(path_);                 // (where another program has it by now, it stays: Windows removes no file that is open)
}

bool cut_to(std::FILE* file, uint64_t bytes) { return std::fflush(file) == 0 && _chsize_s(_fileno(file), (long long)bytes) == 0; }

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

Placed take_free_place(const std::string& copy, const std::string& path, std::string* problem) {
	const int refused = file_step("name", copy);
	if (refused == 0 && MoveFileExW(windows::wide(copy).c_str(), windows::wide(path).c_str(), MOVEFILE_WRITE_THROUGH)) return Placed::Yes;
	const DWORD code = refused == 0 ? GetLastError() : ERROR_DISK_FULL;
	if (code == ERROR_ALREADY_EXISTS || code == ERROR_FILE_EXISTS) return Placed::Taken;
	say(problem, "the new file could not be put in its place: " + windows::error_text(code));
	return Placed::No;
}

bool mark_of(const std::string& path, FileMark& mark) {
	const HANDLE file = CreateFileW(windows::wide(path).c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
	                                OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
	if (file == INVALID_HANDLE_VALUE) return false;
	const bool ok = put_mark(file, mark);
	CloseHandle(file);
	return ok;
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
