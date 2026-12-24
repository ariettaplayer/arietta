// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Arietta's own media layer for the vendored SACD readers (replaces MPD's InputStream-based one).
// Plain files only. `base` lets an image start at an offset inside the file
// (some SACD ISOs carry 65536 extra sectors in front of a standard image).
#include <cstdint>
#include <cstddef>

class sacd_media_t {
protected:
	int64_t base{ 0 };
public:
	void set_base(int64_t _base) { base = _base; }
	sacd_media_t() {}
	virtual ~sacd_media_t() {}
	virtual bool    open(const char* path) = 0;
	virtual bool    close() = 0;
	virtual bool    seek(int64_t position) = 0;
	virtual int64_t get_position() = 0;
	virtual int64_t get_size() = 0;
	virtual size_t  read(void* data, size_t size) = 0;
	virtual int64_t skip(int64_t bytes) = 0;
};

class sacd_media_file_t : public sacd_media_t {
	int fd{ -1 };
	bool unread{ false };
	unsigned unread_times{ 0 };
public:
	sacd_media_file_t() = default;
	~sacd_media_file_t() override;
	bool    open(const char* path) override;
	bool    close() override;
	bool    seek(int64_t position) override;
	int64_t get_position() override;
	int64_t get_size() override;
	size_t  read(void* data, size_t size) override;
	int64_t skip(int64_t bytes) override;
	// The last read() gave less than asked for because the file could not be read there (a disk with a
	// bad spot, a share that went away), and not because it ends. Until the next seek().
	bool    failed() const { return unread; }
	// How often that happened since the file was opened.
	unsigned failures() const { return unread_times; }
};
