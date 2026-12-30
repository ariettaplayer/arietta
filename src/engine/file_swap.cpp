// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// What file_swap.h does the same on every system; the rest is in file_swap_posix.cpp and
// file_swap_windows.cpp.
#include "engine/file_swap.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <map>
#include <random>
#include <unordered_map>
#include <vector>

#include "engine/file_seek.h"
#include "engine/sha256.h"

namespace arietta {

namespace fs = std::filesystem;

namespace {

constexpr const char* kFront = ".arietta-";
constexpr const char* kBack = ".writing";
constexpr const char* kAside = ".aside";

// FNV-1a: only to make one name out of another, the same every time.
uint64_t hash_of(const std::string& s) {
	uint64_t h = 1469598103934665603ull;
	for (const unsigned char c : s) {
		h ^= c;
		h *= 1099511628211ull;
	}
	return h;
}

std::string figures(uint64_t n) {
	char text[24];
	std::snprintf(text, sizeof text, "%016llx", (unsigned long long)n);
	return text;
}

bool are_figures(const std::string& text) { return text.size() == 16 && text.find_first_not_of("0123456789abcdef") == std::string::npos; }

}  // namespace

namespace {

// ".arietta-<the file's name in figures>-<chance>.writing.flac"
std::string hidden_name(const std::string& path, const char* back) {
	const fs::path p(path);
	std::random_device random;
	const uint64_t chance = (uint64_t)random() << 32 ^ random();
	return (p.parent_path() / (kFront + figures(hash_of(p.filename().generic_string())) + "-" + figures(chance) + back + p.extension().generic_string())).generic_string();
}

bool is_hidden_name(const std::string& name, const std::string& path, const char* kind) {
	const fs::path n(name), p(path);
	const std::string front = kFront + figures(hash_of(p.filename().generic_string())) + "-", back = kind + p.extension().generic_string();
	const std::string file = n.filename().generic_string();
	return n.parent_path() == p.parent_path() && file.size() == front.size() + 16 + back.size() && file.starts_with(front) && file.ends_with(back) && are_figures(file.substr(front.size(), 16));
}

}  // namespace

std::string working_copy_name(const std::string& path) { return hidden_name(path, kBack); }
bool is_working_copy_name(const std::string& name, const std::string& path) { return is_hidden_name(name, path, kBack); }
std::string aside_name(const std::string& path) { return hidden_name(path, kAside); }
bool is_aside_name(const std::string& name, const std::string& path) { return is_hidden_name(name, path, kAside); }

void clear_left_copies(const std::vector<std::string>& paths) {
	std::map<fs::path, std::unordered_multimap<std::string, std::string>> wanted;       // by folder: the files, by their names in figures
	for (const std::string& path : paths) wanted[fs::path(path).parent_path()].emplace(figures(hash_of(fs::path(path).filename().generic_string())), path);
	const size_t front = std::strlen(kFront);
	for (const auto& [folder, files] : wanted) {
		std::error_code e, f;
		std::vector<fs::path> old;
		fs::directory_iterator it(folder.empty() ? "." : folder, e);
		for (const fs::directory_iterator end; !e && it != end; it.increment(e)) {
			const std::string name = it->path().filename().generic_string();
			if (!name.starts_with(kFront) || name.size() < front + 16) continue;
			const auto [from, to] = files.equal_range(name.substr(front, 16));
			// (The one name an Arietta before 1.0.0 gave them had no chance in it.)
			if (std::none_of(from, to, [&](const auto& one) { return is_working_copy_name((folder / name).generic_string(), one.second) || name == kFront + one.first + kBack + fs::path(one.second).extension().generic_string(); })) continue;
			if (it->symlink_status(f).type() != fs::file_type::regular || f) continue;
			const auto written = it->last_write_time(f);
			if (!f && fs::file_time_type::clock::now() - written > std::chrono::hours(24)) old.push_back(it->path());
		}
		for (const fs::path& copy : old) fs::remove(copy, e);
	}
}

bool remove_file(const std::string& path) {
	std::error_code e;
	if (file_step("remove", path) == 0) fs::remove(path, e);
	return !fs::exists(fs::symlink_status(path, e));
}

std::string sum_of(std::FILE* file) {
	if (!file || !seek_to(file, 0)) return {};
	Sha256 sum;
	std::vector<char> piece(1 << 18);
	for (size_t n; (n = std::fread(piece.data(), 1, piece.size(), file)) > 0;) sum.add(piece.data(), n);
	if (std::ferror(file)) return {};
	const Digest d = sum.done();
	return hex(d.data(), d.size());
}

std::string sum_of(const std::string& path) {
	std::error_code e;
	if (file_step("look", path) != 0 || !fs::is_regular_file(fs::symlink_status(path, e))) return {};
	std::FILE* file = std::fopen(path.c_str(), "rb");
	const std::string sum = sum_of(file);
	if (file) std::fclose(file);
	return sum;
}

namespace {
FileSteps& steps() {
	static FileSteps watch;
	return watch;
}
}  // namespace

void watch_file_steps(FileSteps watch) { steps() = std::move(watch); }
int file_step(const char* step, const std::string& path) { return steps() ? steps()(step, path) : 0; }

LockedFile::LockedFile(std::string path, std::FILE* file) : path_(std::move(path)), file_(file) { std::setvbuf(file_, nullptr, _IONBF, 0); }

LockedFile::~LockedFile() {
	if (file_) std::fclose(file_);
}

WorkingFile::WorkingFile(std::string name, std::FILE* file) : name_(std::move(name)), file_(file) { std::setvbuf(file_, nullptr, _IONBF, 0); }

WorkingFile::~WorkingFile() {
	if (!file_) return;
	const bool mine = in_place();
	std::fclose(file_);
	std::error_code e;
	if (mine) fs::remove(name_, e);
}

bool WorkingFile::leave() {
	const bool closed = !file_ || std::fclose(file_) == 0;
	file_ = nullptr;
	return closed;
}

}  // namespace arietta
