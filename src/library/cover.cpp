// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "library/cover.h"

#include <cstdio>
#include <vector>

#include "library/probe.h"
#include "library/probe_pool.h"

namespace arietta {

namespace {

// Pictures larger than this are somebody's scan of a poster, or not pictures. One inside a file
// comes from a helper, whose answers stop at 64 MiB.
constexpr long kLargestPicture = 64L << 20;
constexpr size_t kLargestInside = 32u << 20;

std::string mime_of(const std::string& path, const std::vector<uint8_t>& data) {
	if (data.size() >= 3 && data[0] == 0xFF && data[1] == 0xD8 && data[2] == 0xFF) return "image/jpeg";
	if (data.size() >= 8 && data[0] == 0x89 && data[1] == 'P' && data[2] == 'N' && data[3] == 'G') return "image/png";
	if (data.size() >= 12 && data[0] == 'R' && data[1] == 'I' && data[2] == 'F' && data[3] == 'F' && data[8] == 'W' && data[9] == 'E' && data[10] == 'B' && data[11] == 'P') return "image/webp";
	if (data.size() >= 4 && data[0] == 'G' && data[1] == 'I' && data[2] == 'F' && data[3] == '8') return "image/gif";
	if (data.size() >= 2 && data[0] == 'B' && data[1] == 'M') return "image/bmp";
	const size_t dot = path.rfind('.');
	return dot == std::string::npos ? "application/octet-stream" : "image/" + path.substr(dot + 1);
}

}  // namespace

bool load_embedded_picture(const std::string& audio_file, Picture& out) {
	Tags tags;
	std::vector<Picture> pictures;
	if (!read_tags(audio_file, tags, nullptr, &pictures) || pictures.empty()) return false;
	const Picture* chosen = &pictures[0];
	for (const Picture& p : pictures)
		if (p.kind == "Front Cover") {
			chosen = &p;
			break;
		}
	if (chosen->data.empty() || chosen->data.size() > kLargestInside) return false;
	out = *chosen;
	if (out.mime.empty() || out.mime.find('/') == std::string::npos) out.mime = mime_of(audio_file, out.data);
	return true;
}

bool load_cover(const AlbumRow& album, Picture& out, const std::string& helper) {
	if (album.cover.empty() || !album.cover_embedded) return load_cover(album, out);
	// The whole tag reader on a file nobody has looked at: in a helper, as everything else of a
	// file's content is read (probe.h). Where none can be started, here.
	ProbePool::Options options;
	options.helper = helper;
	options.workers = 1;
	options.seconds_per_file = 20;
	ProbePool pool(options);
	if (!pool.isolated()) return load_embedded_picture(album.cover, out);
	bool found = false;
	pool.ask_all({picture_question(album.cover)}, [&](size_t, std::string&& answer, const std::string& problem) {
		Picture picture;
		if (problem.empty() && unpack(answer, picture) && !picture.data.empty()) {
			out = std::move(picture);
			found = true;
		}
	}, {}, [](std::string_view answer) {
		Picture unused;
		return unpack(answer, unused);
	});
	return found;
}

bool load_cover(const AlbumRow& album, Picture& out) {
	if (album.cover.empty()) return false;
	if (album.cover_embedded) return load_embedded_picture(album.cover, out);
	std::FILE* f = std::fopen(album.cover.c_str(), "rb");
	if (!f) return false;
	std::vector<uint8_t> data;
	uint8_t buffer[65536];
	size_t n;
	bool too_large = false;
	while ((n = std::fread(buffer, 1, sizeof buffer, f)) > 0) {
		data.insert(data.end(), buffer, buffer + n);
		if ((long)data.size() > kLargestPicture) {
			too_large = true;
			break;
		}
	}
	std::fclose(f);
	if (too_large || data.empty()) return false;
	out = Picture{};
	out.mime = mime_of(album.cover, data);
	out.kind = "Front Cover";
	out.data = std::move(data);
	return true;
}

}  // namespace arietta
