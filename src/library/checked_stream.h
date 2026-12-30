// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// A file for TagLib to write tags into that knows whether all of it was written. TagLib's own
// (TagLib::FileStream) passes over what the disk did not take, and its save() says that all went
// well: on a card that filled up while the names and the picture went in, a file with its end
// missing was called made. For files Arietta makes: the converter's and the ripper's.
//
// The same goes for what it cannot read: TagLib takes less than was asked for as the file's end, and a
// file whose length cannot be told as an empty one, and then writes tags over the audio.
//
//   CheckedStream stream(work.file(), work.name());
//   { TagLib::FileRef ref(&stream, false); ...; ref.save(); }
//   stream.close();                     // throws with the reason where anything was not written or read
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include <tiostream.h>

namespace arietta {

class CheckedStream : public TagLib::IOStream {
public:
	// A file opened for reading and writing (WorkingFile), which stays open; its name says to TagLib which kind it is.
	CheckedStream(std::FILE* file, const std::string& name);
	explicit CheckedStream(const std::string& path);
	~CheckedStream() override;
	// All is with the system (and the file, if this opened it, closed). Throws a std::runtime_error where a write,
	// a read, or the closing went wrong.
	void close();

	TagLib::FileName name() const override;
	TagLib::ByteVector readBlock(size_t length) override;
	void writeBlock(const TagLib::ByteVector& data) override;
	void insert(const TagLib::ByteVector& data, TagLib::offset_t start = 0, size_t replace = 0) override;
	void removeBlock(TagLib::offset_t start = 0, size_t length = 0) override;
	bool readOnly() const override { return false; }
	bool isOpen() const override { return file_ != nullptr; }
	void seek(TagLib::offset_t offset, Position from = Beginning) override;
	TagLib::offset_t tell() const override { return (TagLib::offset_t)at_; }
	TagLib::offset_t length() override { return (TagLib::offset_t)size_; }
	void truncate(TagLib::offset_t length) override;

private:
	void begin();
	bool read(uint64_t at, void* data, size_t bytes);
	bool write(uint64_t at, const void* data, size_t bytes);
	void failed(int error);
	std::string path_;
	std::FILE* file_ = nullptr;
	bool own_ = false;                 // opened here
	uint64_t at_ = 0, size_ = 0;
	std::string problem_;              // the first thing that went wrong; nothing is written after it
	std::vector<char> piece_;
};

}  // namespace arietta
