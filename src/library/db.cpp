// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "library/db.h"

#include <sqlite3.h>

#include <filesystem>
#include <string_view>
#include <unordered_map>
#include <utility>

namespace arietta {

namespace {

[[noreturn]] void fail(sqlite3* db, const char* doing) {
	throw DbError(std::string("library database: ") + doing + ": " + (db ? sqlite3_errmsg(db) : "no database"));
}

}  // namespace

struct KeptStatements {
	static constexpr size_t kMost = 128;
	std::unordered_map<std::string_view, sqlite3_stmt*> free;   // the text is the statement's own
	bool closed = false;                                         // the connection is gone

	sqlite3_stmt* take(const char* sql) {
		const auto it = free.find(sql);
		if (it == free.end()) return nullptr;
		sqlite3_stmt* const s = it->second;
		free.erase(it);
		return s;
	}
	// As new, or finalized where another of the same text is kept or there are enough. (One that
	// is not reset would hold the library open for reading.)
	void give(sqlite3_stmt* s) {
		const char* const sql = sqlite3_sql(s);
		if (closed || !sql || free.size() >= kMost) {
			sqlite3_finalize(s);
			return;
		}
		sqlite3_reset(s);
		sqlite3_clear_bindings(s);
		if (!free.emplace(sql, s).second) sqlite3_finalize(s);
	}
	void close() {
		closed = true;
		for (const auto& [sql, s] : free) sqlite3_finalize(s);
		free.clear();
	}
};

Statement::Statement(sqlite3* db, const char* sql, std::shared_ptr<KeptStatements> home) : db_(db), home_(std::move(home)) {
	if (home_ && (stmt_ = home_->take(sql))) return;
	if (sqlite3_prepare_v2(db, sql, -1, &stmt_, nullptr) != SQLITE_OK) fail(db, sql);
}

void Statement::let_go() {
	if (!stmt_) return;
	if (home_) home_->give(stmt_);
	else sqlite3_finalize(stmt_);
	stmt_ = nullptr;
}

Statement::~Statement() { let_go(); }

Statement::Statement(Statement&& other) noexcept : db_(other.db_), stmt_(std::exchange(other.stmt_, nullptr)), home_(std::move(other.home_)) {}

Statement& Statement::operator=(Statement&& other) noexcept {
	if (this != &other) {
		let_go();
		db_ = other.db_;
		stmt_ = std::exchange(other.stmt_, nullptr);
		home_ = std::move(other.home_);
	}
	return *this;
}

Statement& Statement::bind(int at, int64_t value) {
	if (sqlite3_bind_int64(stmt_, at, value) != SQLITE_OK) fail(db_, "bind");
	return *this;
}

Statement& Statement::bind(int at, double value) {
	if (sqlite3_bind_double(stmt_, at, value) != SQLITE_OK) fail(db_, "bind");
	return *this;
}

Statement& Statement::bind(int at, std::string_view text) {
	if (sqlite3_bind_text(stmt_, at, text.data(), (int)text.size(), SQLITE_TRANSIENT) != SQLITE_OK) fail(db_, "bind");
	return *this;
}

Statement& Statement::bind_null(int at) {
	if (sqlite3_bind_null(stmt_, at) != SQLITE_OK) fail(db_, "bind");
	return *this;
}

bool Statement::step() {
	const int result = sqlite3_step(stmt_);
	if (result == SQLITE_ROW) return true;
	if (result == SQLITE_DONE) return false;
	fail(db_, sqlite3_sql(stmt_));
}

void Statement::run() {
	while (step()) {
	}
	reset();
}

void Statement::reset() {
	sqlite3_reset(stmt_);
	sqlite3_clear_bindings(stmt_);
}

int64_t Statement::integer(int column) const { return sqlite3_column_int64(stmt_, column); }
double Statement::real(int column) const { return sqlite3_column_double(stmt_, column); }
bool Statement::is_null(int column) const { return sqlite3_column_type(stmt_, column) == SQLITE_NULL; }

std::string Statement::text(int column) const {
	const unsigned char* s = sqlite3_column_text(stmt_, column);
	return s ? std::string((const char*)s, (size_t)sqlite3_column_bytes(stmt_, column)) : std::string();
}

Db::Db(const std::string& path) : Db(path, Opening::ReadWrite) {}

namespace {
// A file's name as SQLite's address of it ("file:///C:/x%20y.db"): every byte but letters,
// figures, "-._~", "/" and ":" written as %XX, so that a "?" or "#" in a name stays part of it.
std::string file_address(const std::string& given) {
	// (An address has no place it begins at: "backup/library.db" would be sought at the top of the disk.)
	const std::string path = std::filesystem::absolute(std::filesystem::path(given)).generic_string();
	std::string out = "file://";
	if (path.empty() || path[0] != '/') out += '/';
	static const char kFigures[] = "0123456789ABCDEF";
	for (const unsigned char c : path) {
		const bool plain = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '.' || c == '_' || c == '~' || c == '/' || c == ':';
		if (plain) out += (char)c;
		else {
			out += '%';
			out += kFigures[c >> 4];
			out += kFigures[c & 15];
		}
	}
	return out + "?immutable=1";
}
}  // namespace

Db::Db(const std::string& path, Opening how) {
	int flags = SQLITE_OPEN_NOMUTEX;
	std::string name = path;
	if (how == Opening::ReadWrite) flags |= SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE;
	else flags |= SQLITE_OPEN_READONLY;
	if (how == Opening::AsItIs) {
		flags |= SQLITE_OPEN_URI;
		name = file_address(path);
	}
	if (sqlite3_open_v2(name.c_str(), &db_, flags, nullptr) != SQLITE_OK) {
		const std::string why = db_ ? sqlite3_errmsg(db_) : "out of memory";
		if (db_) sqlite3_close(db_);
		db_ = nullptr;
		throw DbError("library database: cannot open " + path + ": " + why);
	}
	sqlite3_busy_timeout(db_, 5000);
	kept_ = std::make_shared<KeptStatements>();
}

Db::~Db() {
	if (kept_) kept_->close();
	if (db_) sqlite3_close_v2(db_);   // with the last of its statements, should one still be somewhere
}

void Db::exec(const char* sql) {
	char* message = nullptr;
	if (sqlite3_exec(db_, sql, nullptr, nullptr, &message) != SQLITE_OK) {
		const std::string why = message ? message : "unknown error";
		sqlite3_free(message);
		throw DbError("library database: " + why + " in: " + sql);
	}
}

void Db::add_text_function(const char* name, std::string (*function)(std::string_view)) {
	const auto call = [](sqlite3_context* context, int, sqlite3_value** values) {
		const auto fn = (std::string (*)(std::string_view))sqlite3_user_data(context);
		const unsigned char* text = sqlite3_value_text(values[0]);
		if (!text) {
			sqlite3_result_null(context);
			return;
		}
		const std::string out = fn(std::string_view((const char*)text, (size_t)sqlite3_value_bytes(values[0])));
		sqlite3_result_text(context, out.data(), (int)out.size(), SQLITE_TRANSIENT);
	};
	if (sqlite3_create_function(db_, name, 1, SQLITE_UTF8 | SQLITE_DETERMINISTIC, (void*)function, call, nullptr, nullptr) != SQLITE_OK) fail(db_, name);
}

void Db::add_number_function(const char* name, int64_t (*function)(int64_t, int64_t)) {
	const auto call = [](sqlite3_context* context, int, sqlite3_value** values) {
		const auto fn = (int64_t (*)(int64_t, int64_t))sqlite3_user_data(context);
		sqlite3_result_int64(context, fn(sqlite3_value_int64(values[0]), sqlite3_value_int64(values[1])));
	};
	if (sqlite3_create_function(db_, name, 2, SQLITE_UTF8 | SQLITE_DETERMINISTIC, (void*)function, call, nullptr, nullptr) != SQLITE_OK) fail(db_, name);
}

int64_t Db::last_id() const { return sqlite3_last_insert_rowid(db_); }
int64_t Db::changes() const { return sqlite3_changes64(db_); }

void Db::wait_at_most(int ms) { sqlite3_busy_timeout(db_, ms); }

std::string Db::file() const {
	const char* name = sqlite3_db_filename(db_, "main");
	return name ? name : "";
}

}  // namespace arietta
