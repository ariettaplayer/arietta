// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "library/flac_tags.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <functional>
#include <memory>

#include "engine/file_seek.h"
#include "engine/file_swap.h"

namespace arietta {

namespace {

constexpr unsigned kPadding = 1, kComments = 4;
constexpr size_t kLargestBlock = 0xFFFFFF;         // a block's length has three bytes
constexpr uint64_t kMostMetadata = 512ull << 20;   // more than any real file has; a bound for what is read into memory

struct Closer {
	void operator()(std::FILE* f) const {
		if (f) std::fclose(f);
	}
};
using File = std::unique_ptr<std::FILE, Closer>;

void say(std::string* problem, const std::string& what) {
	if (problem) *problem = what;
}

bool read_exactly(std::FILE* f, uint8_t* to, size_t n) { return n == 0 || std::fread(to, 1, n, f) == n; }

uint32_t le32(const uint8_t* p) { return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
void put_le32(std::vector<uint8_t>& out, uint32_t v) {
	for (int i = 0; i < 4; ++i) out.push_back((uint8_t)(v >> (8 * i)));
}

// The name of an entry "NAME=value", in capitals.
std::string name_of(const std::string& entry) {
	std::string name = entry.substr(0, entry.find('='));
	for (char& c : name) c = (char)std::toupper((unsigned char)c);
	return name;
}

std::string capitals(std::string s) {
	for (char& c : s) c = (char)std::toupper((unsigned char)c);
	return s;
}

bool parse_comments(const std::vector<uint8_t>& block, std::string& vendor, std::vector<std::string>& entries) {
	size_t at = 0;
	const auto text = [&](std::string& out) {
		if (block.size() - at < 4) return false;
		const uint32_t length = le32(block.data() + at);
		at += 4;
		if (block.size() - at < length) return false;
		out.assign((const char*)block.data() + at, length);
		at += length;
		return true;
	};
	if (!text(vendor) || block.size() - at < 4) return false;
	const uint32_t count = le32(block.data() + at);
	at += 4;
	if (count > block.size() / 4) return false;
	entries.clear();
	for (uint32_t i = 0; i < count; ++i) {
		std::string entry;
		if (!text(entry)) return false;
		entries.push_back(std::move(entry));
	}
	return at == block.size();
}

std::vector<uint8_t> render_comments(const std::string& vendor, const std::vector<std::string>& entries) {
	std::vector<uint8_t> out;
	put_le32(out, (uint32_t)vendor.size());
	out.insert(out.end(), vendor.begin(), vendor.end());
	put_le32(out, (uint32_t)entries.size());
	for (const std::string& entry : entries) {
		put_le32(out, (uint32_t)entry.size());
		out.insert(out.end(), entry.begin(), entry.end());
	}
	return out;
}

void apply(std::vector<std::string>& entries, const std::vector<FlacEdit>& edits) {
	for (const auto& [name, values] : edits) {
		const std::string wanted = capitals(name);
		size_t place = entries.size();
		for (size_t i = entries.size(); i-- > 0;) {
			if (name_of(entries[i]) != wanted) continue;
			entries.erase(entries.begin() + (ptrdiff_t)i);
			place = i;
		}
		place = std::min(place, entries.size());
		for (size_t i = 0; i < values.size(); ++i) entries.insert(entries.begin() + (ptrdiff_t)(place + i), wanted + "=" + values[i]);
	}
}

// The blocks, read from an open file that stands at its beginning. Leaves the file at the audio.
bool read_blocks(std::FILE* f, FlacBlocks& out, std::string* problem) {
	out = FlacBlocks{};
	uint8_t head[10];
	if (!read_exactly(f, head, 4)) {
		say(problem, "it is too short to be a FLAC file");
		return false;
	}
	uint64_t at = 0;
	if (std::memcmp(head, "ID3", 3) == 0) {
		// A tag of the kind MP3 files have, in front: ten bytes that say how long it is, seven bits a byte.
		if (!read_exactly(f, head + 4, 6)) {
			say(problem, "it is too short to be a FLAC file");
			return false;
		}
		const uint64_t length = 10 + ((uint64_t)(head[6] & 0x7F) << 21 | (uint64_t)(head[7] & 0x7F) << 14 | (uint64_t)(head[8] & 0x7F) << 7 | (uint64_t)(head[9] & 0x7F)) +
		                        ((head[5] & 0x10) ? 10 : 0);
		if (length > kMostMetadata) {
			say(problem, "the tag in front of it is too long to be true");
			return false;
		}
		out.front.assign(head, head + 10);
		out.front.resize((size_t)length);
		if (!read_exactly(f, out.front.data() + 10, (size_t)length - 10) || !read_exactly(f, head, 4)) {
			say(problem, "it ends inside the tag in front of it");
			return false;
		}
		at = length;
	}
	if (std::memcmp(head, "fLaC", 4) != 0) {
		say(problem, "it does not begin as a FLAC file does");
		return false;
	}
	at += 4;
	uint64_t total = 0;
	for (bool last = false; !last;) {
		if (!read_exactly(f, head, 4)) {
			say(problem, "it ends inside its tags");
			return false;
		}
		last = (head[0] & 0x80) != 0;
		FlacBlocks::Block block;
		block.kind = head[0] & 0x7F;
		const size_t length = (size_t)head[1] << 16 | (size_t)head[2] << 8 | head[3];
		total += length;
		if (block.kind == 127 || total > kMostMetadata || out.blocks.size() > 100000) {
			say(problem, "its tags are not what a FLAC file's can be");
			return false;
		}
		block.content.resize(length);
		if (!read_exactly(f, block.content.data(), length)) {
			say(problem, "it ends inside its tags");
			return false;
		}
		at += 4 + length;
		out.blocks.push_back(std::move(block));
	}
	out.audio_at = at;
	if (out.blocks.empty() || out.blocks[0].kind != 0) {
		say(problem, "it does not begin as a FLAC file does");
		return false;
	}
	for (const FlacBlocks::Block& block : out.blocks) {
		if (block.kind != kComments) continue;
		if (out.has_comments) {
			say(problem, "it has two blocks of comments");
			return false;
		}
		if (!parse_comments(block.content, out.vendor, out.comments)) {
			say(problem, "its comments cannot be read");
			return false;
		}
		out.has_comments = true;
	}
	return true;
}

bool copy_rest(std::FILE* from, std::FILE* to) {
	std::vector<uint8_t> piece(1 << 20);
	for (;;) {
		const size_t n = std::fread(piece.data(), 1, piece.size(), from);
		if (n > 0 && std::fwrite(piece.data(), 1, n, to) != n) return false;
		if (n < piece.size()) return std::ferror(from) == 0;
	}
}

// `into` opens what it is written into, once it is known that there is something to write.
bool rewrite(const std::string& from, const std::function<std::FILE*()>& into, const std::vector<FlacEdit>& edits, std::string* problem) {
	const File in(std::fopen(from.c_str(), "rb"));
	if (!in) {
		say(problem, "it cannot be opened");
		return false;
	}
	FlacBlocks was;
	if (!read_blocks(in.get(), was, problem)) return false;
	if (!was.has_comments) {
		say(problem, "it has no block of comments");
		return false;
	}
	std::vector<std::string> entries = was.comments;
	apply(entries, edits);
	std::vector<FlacBlocks::Block> blocks = was.blocks;
	long long grown = 0;
	for (FlacBlocks::Block& block : blocks) {
		if (block.kind != kComments) continue;
		std::vector<uint8_t> content = render_comments(was.vendor, entries);
		grown = (long long)content.size() - (long long)block.content.size();
		block.content = std::move(content);
		if (block.content.size() > kLargestBlock) {
			say(problem, "its comments would be longer than a FLAC file can hold");
			return false;
		}
	}
	// So that the audio need not move: what the comments grow by is taken from the padding, and
	// what they shrink by is given to it. The last padding there is, as the room that is meant for this.
	for (size_t i = blocks.size(); i-- > 0 && grown != 0;) {
		FlacBlocks::Block& block = blocks[i];
		if (block.kind != kPadding) continue;
		const long long size = (long long)block.content.size();
		if (grown > 0 && size >= grown) {
			block.content.resize((size_t)(size - grown));
			grown = 0;
		} else if (grown < 0 && size - grown <= (long long)kLargestBlock) {
			block.content.resize((size_t)(size - grown), 0);
			grown = 0;
		}
		break;
	}
	// No padding to give to, and room for a block of it (four bytes say what it is): one is made.
	if (grown <= -4 && std::none_of(blocks.begin(), blocks.end(), [](const FlacBlocks::Block& b) { return b.kind == kPadding; })) {
		FlacBlocks::Block padding;
		padding.kind = kPadding;
		padding.content.assign((size_t)(-grown - 4), 0);
		blocks.push_back(std::move(padding));
	}

	// It may be a copy of the file with rights and owner that are to stay: its content is replaced, not the file.
	std::FILE* const out = into();
	if (!out) {
		say(problem, "the copy beside it cannot be written to");
		return false;
	}
	bool ok = seek_to(out, 0) && (was.front.empty() || std::fwrite(was.front.data(), 1, was.front.size(), out) == was.front.size());
	ok = ok && std::fwrite("fLaC", 1, 4, out) == 4;
	for (size_t i = 0; ok && i < blocks.size(); ++i) {
		const size_t length = blocks[i].content.size();
		const uint8_t head[4] = {(uint8_t)(blocks[i].kind | (i + 1 == blocks.size() ? 0x80 : 0)), (uint8_t)(length >> 16), (uint8_t)(length >> 8), (uint8_t)length};
		ok = std::fwrite(head, 1, 4, out) == 4 && (length == 0 || std::fwrite(blocks[i].content.data(), 1, length, out) == length);
	}
	// The audio, as it is: the reading stands where it begins.
	ok = ok && copy_rest(in.get(), out) && std::fflush(out) == 0;
	const int64_t end = ok ? told(out) : -1;
	ok = end >= 0 && cut_to(out, (uint64_t)end);
	if (!ok) say(problem, "the copy beside it could not be written (is the disk full?)");
	return ok;
}

}  // namespace

bool read_flac_blocks(const std::string& path, FlacBlocks& out, std::string* problem) {
	const File f(std::fopen(path.c_str(), "rb"));
	if (!f) {
		say(problem, "it cannot be opened");
		return false;
	}
	return read_blocks(f.get(), out, problem);
}

bool rewrite_flac_comments(const std::string& from, const std::string& to, const std::vector<FlacEdit>& edits, std::string* problem) {
	File out;
	return rewrite(from, [&] { return out.reset(std::fopen(to.c_str(), "wb")), out.get(); }, edits, problem);
}

bool rewrite_flac_comments(const std::string& from, std::FILE* to, const std::vector<FlacEdit>& edits, std::string* problem) {
	return rewrite(from, [&] { return to; }, edits, problem);
}

bool only_comments_differ(const std::string& before, const std::string& after, const std::vector<FlacEdit>& edits, std::string* problem) {
	const File a(std::fopen(before.c_str(), "rb")), b(std::fopen(after.c_str(), "rb"));
	if (!a || !b) {
		say(problem, "one of the two cannot be opened");
		return false;
	}
	FlacBlocks was, is;
	if (!read_blocks(a.get(), was, problem) || !read_blocks(b.get(), is, problem)) return false;
	if (was.front != is.front) {
		say(problem, "what stands in front of the FLAC file is not as it was");
		return false;
	}
	// The blocks but for comments and padding: the same ones, in the same order.
	const auto others = [](const FlacBlocks& f) {
		std::vector<const FlacBlocks::Block*> out;
		for (const FlacBlocks::Block& block : f.blocks)
			if (block.kind != kComments && block.kind != kPadding) out.push_back(&block);
		return out;
	};
	const auto x = others(was), y = others(is);
	if (x.size() != y.size()) {
		say(problem, "it would not have the blocks it had");
		return false;
	}
	for (size_t i = 0; i < x.size(); ++i)
		if (x[i]->kind != y[i]->kind || x[i]->content != y[i]->content) {
			say(problem, "a block of it (kind " + std::to_string(x[i]->kind) + ") would not stay as it is");
			return false;
		}
	std::vector<std::string> expected = was.comments;
	apply(expected, edits);
	if (!was.has_comments || !is.has_comments || is.vendor != was.vendor || is.comments != expected) {
		say(problem, "its other comments would not stay as they are");
		return false;
	}
	// The audio: byte for byte to the end of both files.
	std::vector<uint8_t> p(1 << 20), q(1 << 20);
	for (;;) {
		const size_t n = std::fread(p.data(), 1, p.size(), a.get()), m = std::fread(q.data(), 1, q.size(), b.get());
		if (n != m || std::memcmp(p.data(), q.data(), n) != 0) {
			say(problem, "its audio would not stay as it is");
			return false;
		}
		if (n < p.size()) break;
	}
	return true;
}

}  // namespace arietta
