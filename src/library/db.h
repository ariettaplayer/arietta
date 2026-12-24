// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// A thin layer over SQLite: a database and prepared statements that close themselves, and errors
// as exceptions.
#include <cstdint>
#include <stdexcept>
#include <memory>
#include <string>
#include <string_view>

struct sqlite3;
struct sqlite3_stmt;

namespace arietta {

class DbError : public std::runtime_error {
public:
	using std::runtime_error::runtime_error;
};

// The statements a connection has prepared and nobody uses now, by their text: preparing one takes
// longer than running most of them, and a scan runs some twenty-five for every file.
struct KeptStatements;

class Statement {
public:
	Statement() = default;
	Statement(sqlite3* db, const char* sql, std::shared_ptr<KeptStatements> home = {});
	~Statement();
	Statement(Statement&& other) noexcept;
	Statement& operator=(Statement&& other) noexcept;
	Statement(const Statement&) = delete;
	Statement& operator=(const Statement&) = delete;

	// Values for the "?" places, counted from 1. Text is copied.
	Statement& bind(int at, int64_t value);
	Statement& bind(int at, int value) { return bind(at, (int64_t)value); }
	Statement& bind(int at, double value);
	Statement& bind(int at, std::string_view text);
	Statement& bind(int at, const char* text) { return bind(at, std::string_view(text)); }
	Statement& bind_null(int at);
	// Text, or nothing in the database where the text is empty.
	Statement& bind_or_null(int at, std::string_view text) { return text.empty() ? bind_null(at) : bind(at, text); }
	Statement& bind_or_null(int at, int64_t value) { return value == 0 ? bind_null(at) : bind(at, value); }

	bool step();                       // true: a row is there to be read
	void run();                        // for statements that return nothing; ready for new values afterwards
	void reset();

	int64_t integer(int column) const;
	double real(int column) const;
	std::string text(int column) const;
	bool is_null(int column) const;

private:
	void let_go();                     // back to the connection's kept ones, or finalized

	sqlite3* db_ = nullptr;
	sqlite3_stmt* stmt_ = nullptr;
	std::shared_ptr<KeptStatements> home_;
};

class Db {
public:
	// How a file is opened: to change it; only to read it; or as it is, read without a lock or a
	// file beside it (SQLite's "immutable": for a copy nothing else writes, such as a backup's).
	enum class Opening { ReadWrite, ReadOnly, AsItIs };
	explicit Db(const std::string& path);      // ":memory:" for a database that lives in memory only
	Db(const std::string& path, Opening how);
	~Db();
	Db(const Db&) = delete;
	Db& operator=(const Db&) = delete;

	void exec(const char* sql);
	// A function of one text for use in SQL (always the same answer for the same text).
	void add_text_function(const char* name, std::string (*function)(std::string_view));
	// And one of two whole numbers.
	void add_number_function(const char* name, int64_t (*function)(int64_t, int64_t));
	Statement prepare(const char* sql) { return Statement(db_, sql, kept_); }
	Statement prepare(const std::string& sql) { return Statement(db_, sql.c_str(), kept_); }
	int64_t last_id() const;
	int64_t changes() const;
	void wait_at_most(int ms);         // for another connection's change to end (5 s unless set)
	std::string file() const;          // the file it is kept in; "" for one in memory
	sqlite3* handle() { return db_; }

private:
	sqlite3* db_ = nullptr;
	std::shared_ptr<KeptStatements> kept_;
};

// Everything between its making and commit() happens entirely or not at all.
class Transaction {
public:
	explicit Transaction(Db& db) : db_(db) { db_.exec("BEGIN IMMEDIATE"); }
	~Transaction() {
		if (!done_) {
			try {
				db_.exec("ROLLBACK");
			} catch (const DbError&) {
			}
		}
	}
	void commit() {
		db_.exec("COMMIT");
		done_ = true;
	}

private:
	Db& db_;
	bool done_ = false;
};

}  // namespace arietta
