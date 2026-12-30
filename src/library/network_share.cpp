// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// Whether a library folder lies on a network share (watch.h).
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <vector>

#include "library/watch.h"

#ifdef _WIN32
#include <windows.h>

#include "engine/windows_text.h"
#endif

namespace arietta {

namespace {

// mountinfo writes a space, a tab, a line break and a backslash in a name as \040, \011, \012 and \134.
std::string unescape(const std::string& field) {
	std::string out;
	for (size_t i = 0; i < field.size(); ++i) {
		const bool octal = field[i] == '\\' && i + 3 < field.size() && field[i + 1] >= '0' && field[i + 1] <= '3' && field[i + 2] >= '0' && field[i + 2] <= '7' &&
		                   field[i + 3] >= '0' && field[i + 3] <= '7';
		if (octal) {
			out += (char)((field[i + 1] - '0') * 64 + (field[i + 2] - '0') * 8 + (field[i + 3] - '0'));
			i += 3;
		} else {
			out += field[i];
		}
	}
	return out;
}

bool inside(const std::string& path, const std::string& point) {
	if (point == "/") return !path.empty() && path[0] == '/';
	return path == point || (path.size() > point.size() && path.compare(0, point.size(), point) == 0 && path[point.size()] == '/');
}

}  // namespace

bool mount_of(const std::string& path, const std::string& mountinfo, std::string& point, std::string& type) {
	// Each line: id, parent, device, root, mount point, options, optional fields, "-", type, source, options.
	// The mount a path is on is the last one listed whose point holds it with the longest point
	// (a later mount over the same point hides the earlier one).
	std::istringstream lines(mountinfo);
	std::string line;
	bool found = false;
	while (std::getline(lines, line)) {
		std::istringstream fields(line);
		std::vector<std::string> f;
		for (std::string w; fields >> w;) f.push_back(w);
		if (f.size() < 7) continue;
		size_t dash = 6;
		while (dash < f.size() && f[dash] != "-") ++dash;
		if (dash + 1 >= f.size()) continue;
		const std::string at = unescape(f[4]);
		if (!inside(path, at)) continue;
		if (found && at.size() < point.size()) continue;
		point = at;
		type = f[dash + 1];
		found = true;
	}
	return found;
}

std::string mounts_about(const std::vector<std::string>& folders, const std::string& mountinfo) {
	std::istringstream lines(mountinfo);
	std::string line, out;
	while (std::getline(lines, line)) {
		std::istringstream fields(line);
		std::string id, parent, device, root, at;
		if (!(fields >> id >> parent >> device >> root >> at)) continue;
		at = unescape(at);
		for (const std::string& folder : folders)
			if (inside(folder, at) || inside(at, folder)) {
				out += id + " " + device + " " + root + " " + at + "\n";
				break;
			}
	}
	return out;
}

bool network_file_system(const std::string& type) {
	static const char* const kNetwork[] = {"nfs", "nfs4", "cifs", "smb3", "smbfs", "ceph", "9p", "afs", "coda", "ncpfs", "glusterfs", "lustre", "davfs", "gfs2", "ocfs2",
	                                       "fuse.sshfs", "fuse.rclone", "fuse.s3fs", "fuse.gvfsd-fuse", "fuse.glusterfs", "fuse.ceph-fuse", "fuse.davfs2", "fuse.curlftpfs", "fuse.smbnetfs",
	                                       "fuse.goofys", "fuse.gcsfuse", "fuse.juicefs", "fuse.mergerfs.remote"};
	for (const char* known : kNetwork)
		if (type == known) return true;
	return false;
}

std::set<std::string> disks_mounted_in(const std::string& folder) {
	std::set<std::string> out;
	const auto take = [&](const std::string& at, const std::string& base) {
		if (at.size() > base.size() + 1 && at.compare(0, base.size(), base) == 0 && at[base.size()] == '/') out.insert(at.substr(base.size() + 1));
	};
	if (const char* given = std::getenv("ARIETTA_TEST_DISKS")) {
		std::istringstream names(given);
		for (std::string name; std::getline(names, name, '|');) take(name, folder);
	}
#if defined(__linux__)
	std::error_code error;
	const std::filesystem::path canonical = std::filesystem::weakly_canonical(std::filesystem::path(folder), error);
	const std::string base = error || canonical == "/" ? (folder == "/" ? "" : folder) : canonical.generic_string();
	std::ifstream lines("/proc/self/mountinfo");
	for (std::string line; std::getline(lines, line);) {
		std::istringstream fields(line);
		std::string id, parent, device, root, at;
		if (fields >> id >> parent >> device >> root >> at) take(unescape(at), base);
	}
#endif
	return out;
}

bool on_network_share(const std::string& folder) {
	if (const char* given = std::getenv("ARIETTA_TEST_NETWORK_SHARES")) {
		std::istringstream names(given);
		for (std::string name; std::getline(names, name, '|');)
			if (!name.empty() && (folder == name || folder.rfind(name + "/", 0) == 0)) return true;
	}
#if defined(__linux__)
	std::error_code error;
	const std::filesystem::path canonical = std::filesystem::weakly_canonical(std::filesystem::path(folder), error);
	const std::string path = error ? folder : canonical.generic_string();
	std::ifstream file("/proc/self/mountinfo");
	if (!file) return false;
	std::stringstream text;
	text << file.rdbuf();
	std::string point, type;
	return mount_of(path, text.str(), point, type) && network_file_system(type);
#elif defined(_WIN32)
	if (folder.size() >= 2 && (folder[0] == '/' || folder[0] == '\\') && (folder[1] == '/' || folder[1] == '\\')) return true;
	if (folder.size() >= 2 && folder[1] == ':') {
		const std::wstring drive = windows::wide(folder.substr(0, 2) + "\\");
		return GetDriveTypeW(drive.c_str()) == DRIVE_REMOTE;
	}
	return false;
#else
	return false;
#endif
}

}  // namespace arietta
