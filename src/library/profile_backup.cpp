// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "library/profile_backup.h"

#include "library/paths.h"

#include "engine/json_lite.h"
#include "engine/sha256.h"
#include "library/db.h"

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <map>
#include <random>
#include <string_view>

namespace fs = std::filesystem;

namespace arietta {

namespace {

const char* const kAssets[] = {"equalisers", "corrections", "pictures", "lyrics"};
const std::string kDatabase = "library.db";
const std::string kState = "session.json";
const std::string kQueue = "session.json.queue";
const std::string kManifest = "backup.json";
// What of the state file belongs to no one computer. An output, its permissions, sign-ins and
// the keys of phones and endpoints stay behind: a new computer has its own.
const char* const kSessionKeys[] = {"version", "index", "position", "volumeDb", "repeat", "shuffle", "loudness",
                                    "loudnessTarget", "deemphasis", "crossfade", "speed", "presets"};
const char* const kSettings[] = {"language", "theme", "contrast", "textSize", "compactRows", "artTint",
                                 "artistsShown", "artistsAs", "composersShown", "albumsView", "tracksView", "settingsTab", "visual", "settingsExplanations",
                                 "goOn", "stayAwake", "history", "listeningPeriod", "lyricsShown", "lyricsShifts", "noiseShaping",
                                 "notes", "tray", "keepRunning", "miniAbove", "releases"};
// Where the windows stood on this computer's screens; places and programs of this computer (what
// the converter and the ripper write where, programs in the menus); the door for phones and the
// phones let in; sign-ins; and when GitHub was last asked of a newer Arietta (it is asked again).
const char* const kLeftBehind[] = {"window", "miniWindow", "mini", "convert", "rip", "tools", "remote",
                                   "remotePhones", "servers", "listenbrainzToken", "listenbrainzUser", "lastfmSession", "lastfmUser",
                                   "listenbrainzForgetUntil", "lastfmForgetUntil",
                                   "flicker", "releasesLooked", "releasesNewest", "releasesSaid", "releasesAsked"};
// A queue may be a whole library (23 MiB for a hundred thousand tracks).
constexpr size_t kLongestText = 256u << 20;

[[noreturn]] void refuse(const std::string& why) { throw BackupError(why); }

std::string shown(const fs::path& p) { return p.generic_string(); }

void look_at(const std::atomic<bool>* stop) {
	if (stop && stop->load()) refuse("Stopped");
}

std::string read_file(const fs::path& path) {
	std::ifstream in(path, std::ios::binary);
	if (!in) refuse("Cannot read " + shown(path));
	std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
	if (in.bad()) refuse("Cannot read " + shown(path));
	return text;
}

void write_file(const fs::path& path, const std::string& text) {
	std::ofstream out(path, std::ios::binary | std::ios::trunc);
	out.write(text.data(), (std::streamsize)text.size());
	out.close();
	if (!out) refuse("Cannot write " + shown(path));
}

Json read_json(const fs::path& path) {
	Json value;
	std::string error;
	if (!parse_json(read_file(path), value, &error, kLongestText)) refuse("Damaged " + path.filename().generic_string() + ": " + error);
	return value;
}

bool has(const Json& object, std::string_view name) {
	return object.is_object() && std::find(object.names.begin(), object.names.end(), name) != object.names.end();
}

void check_queue(const Json& queue) {
	if (!queue.is_array()) refuse("Damaged queue");
	for (const Json& item : queue.items)
		if (!item.is_object() || item["path"].kind != Json::Kind::String) refuse("Damaged queue");
}

bool version_one(const Json& state) {
	return state.is_object() && state["version"].kind == Json::Kind::Number && state["version"].number == 1;
}

// Only what belongs to no one computer.
Json portable(const Json& state) {
	if (!version_one(state) || (has(state, "settings") && !state["settings"].is_object())) refuse("Unsupported or damaged session");
	Json clean = Json::object();
	for (const char* key : kSessionKeys)
		if (has(state, key)) clean.set(key, state[key]);
	Json settings = Json::object();
	for (const char* key : kSettings)
		if (has(state["settings"], key)) settings.set(key, state["settings"][key]);
	clean.set("settings", settings);
	return clean;
}

// Whether a state file holds what `portable` gives and nothing else.
bool only_portable(const Json& state) {
	if (!version_one(state) || !state["settings"].is_object()) return false;
	const auto among = [](const std::string& name, const auto& keys) {
		return std::any_of(std::begin(keys), std::end(keys), [&](const char* key) { return name == key; });
	};
	for (const std::string& name : state.names)
		if (name != "settings" && !among(name, kSessionKeys)) return false;
	for (const std::string& name : state["settings"].names)
		if (!among(name, kSettings)) return false;
	return true;
}

// Whether `inner` lies inside `outer` (and is not it), by their names' parts.
bool inside(const fs::path& inner, const fs::path& outer) {
	const auto [o, i] = std::mismatch(outer.begin(), outer.end(), inner.begin(), inner.end());
	return o == outer.end() && i != inner.end();
}

fs::path real(const fs::path& p) { return fs::weakly_canonical(fs::absolute(p)); }

// Where a name leads on the disk, every link on the way to it followed ("empty/hop/../library" is not beside "empty"
// where hop is a link). What it names may be a link itself, or not there yet.
fs::path named(const fs::path& p) {
	fs::path place = fs::absolute(p);
	if (!place.has_filename()) place = place.parent_path();
	return place.filename() == "." || place.filename() == ".." || !place.has_parent_path() ? real(place) : real(place.parent_path()) / place.filename();
}

// The files of the kept folders, by their names from `base`, with "/" between their parts.
std::vector<std::string> assets(const fs::path& base) {
	std::vector<std::string> found;
	for (const char* name : kAssets) {
		const fs::path root = base / name;
		const fs::file_status status = fs::symlink_status(root);
		if (fs::is_symlink(status)) refuse("Linked folder: " + shown(root));
		if (!fs::exists(status)) continue;
		if (!fs::is_directory(status)) refuse("Expected a folder: " + shown(root));
		std::vector<fs::path> pending{root};
		while (!pending.empty()) {
			const fs::path folder = pending.back();
			pending.pop_back();
			for (const fs::directory_entry& entry : fs::directory_iterator(folder)) {
				const fs::file_status s = entry.symlink_status();
				if (fs::is_symlink(s)) refuse("Linked file or folder: " + shown(entry.path()));
				if (fs::is_directory(s)) pending.push_back(entry.path());
				else if (fs::is_regular_file(s)) found.push_back(entry.path().lexically_relative(base).generic_string());
				else refuse("Not a regular file: " + shown(entry.path()));
			}
		}
	}
	std::sort(found.begin(), found.end());
	return found;
}

std::string file_hash(const fs::path& path) {
	std::ifstream in(path, std::ios::binary);
	if (!in) refuse("Cannot read " + shown(path));
	Sha256 hash;
	std::vector<char> piece(1 << 20);
	while (in.read(piece.data(), (std::streamsize)piece.size()) || in.gcount() > 0) hash.add(piece.data(), (size_t)in.gcount());
	if (in.bad()) refuse("Cannot read " + shown(path));
	const Digest digest = hash.done();
	return hex(digest.data(), digest.size());
}

std::vector<std::string> profile_files(const fs::path& folder) {
	std::vector<std::string> names{kDatabase, kState, kQueue};
	for (std::string& name : assets(folder)) names.push_back(std::move(name));
	return names;
}

// Every file of a profile by its name, with its SHA-256. Only names found here are opened, never
// one a manifest gives.
std::map<std::string, std::string> inventory(const fs::path& folder) {
	std::map<std::string, std::string> files;
	for (const std::string& name : profile_files(folder)) {
		const fs::path path = folder / fs::path(name);
		const fs::file_status status = fs::symlink_status(path);
		if (fs::is_symlink(status) || !fs::is_regular_file(status)) refuse("Missing or linked file: " + shown(path));
		files[name] = file_hash(path);
	}
	return files;
}

void copy_files(const fs::path& from, const fs::path& to, const std::vector<std::string>& names, const std::atomic<bool>* stop) {
	for (const std::string& name : names) {
		look_at(stop);
		const fs::path target = to / fs::path(name);
		fs::create_directories(target.parent_path());
		fs::copy_file(from / fs::path(name), target);
	}
}

// Characters of UTF-8 text, as SQLite's substr counts them.
int64_t characters(std::string_view text) {
	return std::count_if(text.begin(), text.end(), [](char c) { return ((unsigned char)c & 0xC0) != 0x80; });
}

BackupSummary describe(const fs::path& folder) {
	BackupSummary summary;
	{
		Db db((folder / kDatabase).generic_string(), Db::Opening::AsItIs);
		db.exec("PRAGMA trusted_schema = OFF");
		Statement check = db.prepare("PRAGMA quick_check");
		std::vector<std::string> said;
		while (check.step()) said.push_back(check.text(0));
		if (said != std::vector<std::string>{"ok"}) refuse("Library integrity check failed");
		if (db.prepare("PRAGMA foreign_key_check").step()) refuse("Library contains broken references");
		Statement version = db.prepare("PRAGMA user_version");
		if (!version.step() || !backup_takes_schema((int)version.integer(0))) refuse("This tool requires Arietta library schema 18 to 21");
		for (Statement roots = db.prepare("SELECT path FROM roots ORDER BY path"); roots.step();) summary.folders.push_back(roots.text(0));
		const auto count = [&](const char* table) {
			Statement s = db.prepare(std::string("SELECT count(*) FROM ") + table);
			return s.step() ? s.integer(0) : 0;
		};
		summary.tracks = count("tracks");
		summary.playlists = count("playlists");
		summary.listens = count("listens");
		summary.track_edits = count("track_edits WHERE substr(field, 1, 1) <> '?'");      // (those with it only mark another: Library::typed_for_another)
	}
	const Json queue = read_json(folder / kQueue);
	check_queue(queue);
	summary.queue = (int64_t)queue.items.size();
	const Json state = read_json(folder / kState);
	portable(state);                           // says what is wrong with a damaged one
	if (!only_portable(state)) refuse("Unexpected settings in backup");
	summary.assets = (int64_t)assets(folder).size();
	return summary;
}

// Makes a profile in a hidden folder beside `destination` and renames it there when whole; on
// any failure, nothing is left.
BackupSummary staged(const fs::path& destination, const std::function<BackupSummary(const fs::path&)>& work) {
	const fs::path place = named(destination);
	if (!place.has_filename() || place == place.root_path()) refuse("Choose a new folder");
	const auto there = [&] {
		const fs::file_status s = fs::symlink_status(place);
		return fs::exists(s) || fs::is_symlink(s);
	};
	if (there()) refuse("Choose a new folder. Already exists: " + shown(place));
	std::random_device random;
	fs::path work_folder;
	for (int tries = 0; work_folder.empty(); ++tries) {
		static const char kFigures[] = "0123456789abcdefghijklmnopqrstuvwxyz";
		std::string name = ".arietta-";
		for (int i = 0; i < 8; ++i) name += kFigures[random() % 36];
		std::error_code error;
		if (fs::create_directory(place.parent_path() / name, error)) work_folder = place.parent_path() / name;
		else if (error || tries > 100) refuse("Cannot make a folder in " + shown(place.parent_path()) + (error ? ": " + error.message() : ""));
	}
	try {
		const fs::path folder = work_folder / "profile";
		fs::create_directory(folder);
		fs::permissions(folder, fs::perms::owner_all);
		BackupSummary summary = work(folder);
		if (there()) refuse("Destination appeared during copy: " + shown(place));
		fs::rename(folder, place);
		std::error_code ignored;
		fs::remove_all(work_folder, ignored);
		return summary;
	} catch (...) {
		std::error_code ignored;
		fs::remove_all(work_folder, ignored);
		throw;
	}
}

// Faults of the file system and the database said as the reasons they are.
BackupSummary guarded(const std::function<BackupSummary()>& work) {
	try {
		return work();
	} catch (const BackupError&) {
		throw;
	} catch (const std::exception& e) {
		throw BackupError(e.what());
	}
}

struct Manifest {
	std::string pictures;
	std::map<std::string, std::string> files;
};

Manifest verify(const fs::path& folder) {
	const fs::path path = folder / kManifest;
	const fs::file_status status = fs::symlink_status(path);
	if (fs::is_symlink(status) || !fs::is_regular_file(status)) refuse("Missing or linked backup manifest");
	const Json data = read_json(path);
	const Json& files = data["files"];
	if (!data.is_object() || data["format"].kind != Json::Kind::Number || data["format"].number != 1 ||
	    data["pictures"].kind != Json::Kind::String || !files.is_object())
		refuse("Unknown backup format");
	Manifest manifest{data["pictures"].string, {}};
	for (size_t i = 0; i < files.names.size(); ++i) {
		if (files.values[i].kind != Json::Kind::String || !manifest.files.emplace(files.names[i], files.values[i].string).second)
			refuse("Backup contents differ from the manifest");
	}
	// What else lies in its folders (a file manager's Thumbs.db) is no part of it, and is not taken along.
	std::vector<std::string> there = profile_files(folder);
	std::sort(there.begin(), there.end());
	for (const auto& [name, hash] : manifest.files) {
		if (!std::binary_search(there.begin(), there.end(), name)) refuse("Missing from the backup: " + name);
		const fs::file_status status_of = fs::symlink_status(folder / fs::path(name));
		if (fs::is_symlink(status_of) || !fs::is_regular_file(status_of)) refuse("Missing or linked file: " + name);
		if (file_hash(folder / fs::path(name)) != hash) refuse("Damaged in the backup: " + name);
	}
	for (const std::string& name : {std::string(kDatabase), std::string(kState), std::string(kQueue)})
		if (!manifest.files.contains(name)) refuse("Backup contents differ from the manifest");
	return manifest;
}

}  // namespace

bool backup_takes_schema(int version) { return version >= 18 && version <= 21; }

std::span<const char* const> settings_taken_along() { return kSettings; }
std::span<const char* const> settings_left_behind() { return kLeftBehind; }

std::string BackupSummary::json() const {
	Json out = Json::object();
	out.set("tracks", Json::of((double)tracks));
	out.set("playlists", Json::of((double)playlists));
	out.set("listens", Json::of((double)listens));
	out.set("track_edits", Json::of((double)track_edits));
	out.set("queue", Json::of((double)queue));
	Json roots = Json::array();
	for (const std::string& folder : folders) roots.push(Json::text(folder));
	out.set("folders", roots);
	out.set("assets", Json::of((double)assets));
	return out.dump();
}

BackupSummary back_up_profile(const fs::path& library, const fs::path& state, const fs::path& destination, const std::atomic<bool>* stop) {
	return guarded([&] {
		const fs::path db_file = named(library);        // the one library, and what lies beside it
		const fs::path base = db_file.parent_path();
		// (The library has its pictures by the name it goes by, which need not be the real one.)
		const fs::path known_as = fs::absolute(library).lexically_normal().parent_path();
		if (!fs::is_regular_file(db_file)) refuse("Library not found: " + shown(db_file));
		for (const char* name : kAssets)
			if (inside(real(destination), real(base / name))) refuse("Choose a destination outside the profile assets");
		return staged(destination, [&](const fs::path& folder) {
			{
				Db db(db_file.generic_string(), Db::Opening::ReadOnly);
				db.prepare("VACUUM INTO ?").bind(1, (folder / kDatabase).generic_string()).run();
			}
			look_at(stop);
			Json session = Json::object();
			session.set("version", Json::of(1));
			if (fs::exists(state)) session = read_json(state);
			std::string queue_text = "[]";
			if (has(session, "queue") && !session["queue"].is_null()) {
				check_queue(session["queue"]);
				queue_text = session["queue"].dump();
			} else if (fs::path queue_file = fs::path(state).concat(".queue"); fs::exists(queue_file)) {
				queue_text = read_file(queue_file);
				Json queue;
				std::string error;
				if (!parse_json(queue_text, queue, &error, kLongestText)) refuse("Damaged queue: " + error);
				check_queue(queue);
			}
			write_file(folder / kState, portable(session).dump() + "\n");
			write_file(folder / kQueue, queue_text);
			copy_files(base, folder, assets(base), stop);
			BackupSummary summary = describe(folder);
			Json files = Json::object();
			for (const auto& [name, hash] : inventory(folder)) files.set(name, Json::text(hash));
			Json manifest = Json::object();
			manifest.set("format", Json::of(1));
			manifest.set("pictures", Json::text(((real(known_as) == base ? known_as : base) / "pictures").generic_string()));
			manifest.set("files", files);
			write_file(folder / kManifest, manifest.dump() + "\n");
			return summary;
		});
	});
}

BackupSummary inspect_backup(const fs::path& folder) {
	return guarded([&] {
		const Manifest manifest = verify(folder);
		BackupSummary summary = describe(folder);
		summary.assets = (int64_t)manifest.files.size() - 3;
		return summary;
	});
}

BackupSummary restore_backup(const fs::path& backup, const fs::path& destination, const std::atomic<bool>* stop) {
	return guarded([&] {
		if (inside(real(destination), real(backup))) refuse("Choose a destination outside the backup");
		const Manifest manifest = verify(backup);
		return staged(destination, [&](const fs::path& folder) {
			std::vector<std::string> names;
			for (const auto& [name, hash] : manifest.files) names.push_back(name);
			copy_files(backup, folder, names, stop);
			if (inventory(folder) != manifest.files) refuse("Backup changed during restore");
			BackupSummary summary = describe(folder);
			// Pictures looked up are kept by their whole names, in the corrections and in the
			// albums' rows: they move to the restored profile's folder.
			const std::string from = manifest.pictures + "/";
			const std::string to = (real(destination) / "pictures").generic_string() + "/";
			Db db((folder / kDatabase).generic_string());
			db.exec("PRAGMA trusted_schema = OFF");
			Transaction change(db);
			// A restored profile has no sign-ins. Its next listener may connect a
			// different account. Leave unsent listens with the original profile.
			db.exec("DELETE FROM outbox");
			for (const char* sql : {"UPDATE albums SET cover = ?1 || substr(cover, ?2) WHERE substr(cover, 1, ?3) = ?4",
			                        "UPDATE track_edits SET value = ?1 || substr(value, ?2) WHERE field = 'picture' AND substr(value, 1, ?3) = ?4"}) {
				db.prepare(sql).bind(1, to).bind(2, characters(from) + 1).bind(3, characters(from)).bind(4, from).run();
			}
			change.commit();
			return summary;
		});
	});
}

std::pair<fs::path, fs::path> selected_profile(const fs::path& library, const fs::path& state) {
	const fs::path marker = fs::path(state).concat(".profile");
	if (!fs::is_regular_file(marker)) return {library, state};
	Json saved;
	if (!parse_json(read_file(marker), saved) || !saved.is_object()) refuse("Invalid profile selection");
	const Json& active = saved["active"];
	// Anything but nothing, false, 0 or "" names one (and is refused below unless it is a name).
	const bool chosen = !(active.is_null() || (active.kind == Json::Kind::Bool && !active.boolean) ||
	                      (active.kind == Json::Kind::Number && active.number == 0) || (active.kind == Json::Kind::String && active.string.empty()));
	if (!chosen || saved["original"].str() != fs::absolute(library).generic_string()) return {library, state};
	// Only a profile's own name, as the window makes it (a UUID in small letters).
	const std::string id = active.str();
	bool well_formed = id.size() == 36;
	for (size_t i = 0; well_formed && i < id.size(); ++i) {
		const char c = id[i];
		well_formed = (i == 8 || i == 13 || i == 18 || i == 23) ? c == '-' : ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'));
	}
	if (!well_formed) refuse("Invalid profile identifier");
	const fs::path folder = fs::absolute(library).parent_path() / "profiles" / id;
	if (!fs::is_regular_file(folder / kDatabase) || !fs::is_regular_file(folder / kState)) refuse("Selected profile is unavailable");
	return {folder / kDatabase, folder / kState};
}

std::string library_in_use(bool make_folder) { return selected_profile(default_library_path(make_folder), default_state_path()).first.generic_string(); }

fs::path default_state_path() {
	const char* xdg = std::getenv("XDG_STATE_HOME");
	if (xdg && *xdg) return fs::path(xdg) / "arietta" / kState;
#ifdef _WIN32
	const char* local = std::getenv("LOCALAPPDATA");
	return fs::path(local ? local : ".") / "Arietta" / kState;
#else
	const char* home = std::getenv("HOME");
	return fs::path(home ? home : ".") / ".local/state/arietta" / kState;
#endif
}

}  // namespace arietta
