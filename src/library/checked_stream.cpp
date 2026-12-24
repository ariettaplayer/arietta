// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "library/checked_stream.h"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <filesystem>
#include <stdexcept>

#include "engine/file_seek.h"

namespace arietta {

namespace {
constexpr size_t kPiece = 256 * 1024;
}

CheckedStream::CheckedStream(const std::string& path) : path_(path) {
	std::error_code e;
	size_ = std::filesystem::file_size(path, e);
	if (e) size_ = 0;
	file_ = std::fopen(path.c_str(), "r+b");
	if (file_) std::setvbuf(file_, nullptr, _IONBF, 0);         // so that what is written is the disk's to take or refuse at once
	else failed(errno);
}

CheckedStream::~CheckedStream() {
	if (file_) std::fclose(file_);
}

void CheckedStream::close() {
	errno = 0;
	if (file_ && std::fclose(file_) != 0) failed(errno);
	file_ = nullptr;
	if (!problem_.empty()) throw std::runtime_error("the new file could not be written whole (" + problem_ + ")");
}

void CheckedStream::failed(int error) {
	if (problem_.empty()) problem_ = error != 0 ? std::strerror(error) : "is the disk full?";
}

TagLib::FileName CheckedStream::name() const {
	return path_.c_str();
}

size_t CheckedStream::read(uint64_t at, void* data, size_t bytes) {
	return file_ && seek_to(file_, at) ? std::fread(data, 1, bytes, file_) : 0;
}

bool CheckedStream::write(uint64_t at, const void* data, size_t bytes) {
	if (!file_ || !problem_.empty()) return false;
	errno = 0;
	if (!seek_to(file_, at) || std::fwrite(data, 1, bytes, file_) != bytes) {
		failed(errno);
		return false;
	}
	size_ = std::max(size_, at + bytes);
	return true;
}

TagLib::ByteVector CheckedStream::readBlock(size_t length) {
	if (at_ >= size_) return {};
	TagLib::ByteVector out((unsigned)std::min<uint64_t>({length, size_ - at_, UINT32_MAX / 2}), 0);
	const size_t n = read(at_, out.data(), out.size());
	at_ += n;
	out.resize((unsigned)n);
	return out;
}

void CheckedStream::writeBlock(const TagLib::ByteVector& data) {
	if (write(at_, data.data(), data.size())) at_ += data.size();
}

// What lies behind the place moves up first, its end first, then the new goes in.
void CheckedStream::insert(const TagLib::ByteVector& data, TagLib::offset_t start, size_t replace) {
	const uint64_t from = std::min((uint64_t)std::max<TagLib::offset_t>(start, 0), size_);
	const uint64_t behind = from + std::min<uint64_t>(replace, size_ - from), to = from + data.size();
	if (to > behind) {
		piece_.resize(kPiece);
		for (uint64_t left = size_ - behind; left > 0;) {
			const size_t n = (size_t)std::min<uint64_t>(left, piece_.size());
			left -= n;
			errno = 0;
			if (read(behind + left, piece_.data(), n) != n) return failed(errno);
			if (!write(to + left, piece_.data(), n)) return;
		}
	}
	if (!write(from, data.data(), data.size())) return;
	if (to < behind) removeBlock((TagLib::offset_t)to, (size_t)(behind - to));
	at_ = to;
}

void CheckedStream::removeBlock(TagLib::offset_t start, size_t length) {
	const uint64_t from = std::min((uint64_t)std::max<TagLib::offset_t>(start, 0), size_);
	const uint64_t gone = std::min<uint64_t>(length, size_ - from), end = size_;
	piece_.resize(kPiece);
	for (uint64_t at = from + gone; at < end;) {
		const size_t n = (size_t)std::min<uint64_t>(end - at, piece_.size());
		errno = 0;
		if (read(at, piece_.data(), n) != n) return failed(errno);
		if (!write(at - gone, piece_.data(), n)) return;
		at += n;
	}
	truncate((TagLib::offset_t)(end - gone));
	at_ = from;
}

void CheckedStream::seek(TagLib::offset_t offset, Position from) {
	const int64_t base = from == Beginning ? 0 : from == Current ? (int64_t)at_ : (int64_t)size_;
	at_ = (uint64_t)std::max<int64_t>(0, base + (int64_t)offset);
}

void CheckedStream::truncate(TagLib::offset_t length) {
	if (!file_ || !problem_.empty()) return;
	std::error_code e;
	std::filesystem::resize_file(path_, (uint64_t)std::max<TagLib::offset_t>(length, 0), e);
	if (e) return failed(e.value());
	size_ = (uint64_t)std::max<TagLib::offset_t>(length, 0);
}

}  // namespace arietta
