// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// Game music (game_music.h): the first byte says which kind of file the rest is (Game Music Emu
// goes by the name's ending first); every song's names, the first second of the first songs,
// and a jump. Game Music Emu is not fuzzed anywhere else; fuzz/README.md says how to build it
// with the sanitizers for this target.
#include <algorithm>
#include <iterator>
#include <vector>

#include "engine/game_music.h"
#include "fuzz_common.h"

using namespace arietta;

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
	static const char* const kEndings[] = {".nsf", ".nsfe", ".spc", ".sp2", ".gbs", ".vgm", ".vgz", ".gym", ".hes", ".kss", ".ay", ".sap"};
	if (size < 1) return 0;
	const std::string path = fuzz::as_file(kEndings[data[0] % std::size(kEndings)], data + 1, size - 1);
	try {
		const std::vector<GameSong> songs = game_songs_here(path);
		std::vector<uint8_t> piece(16384);
		for (int i = 0; i < (int)std::min<size_t>(songs.size(), 4); ++i) {
			try {
				std::unique_ptr<Source> song = open_game_music_here({path, songs.size() > 1 ? i : -1});
				size_t total = 0;
				while (total < song->format().rate * 4u) {
					const size_t n = song->read(piece.data(), piece.size());
					if (n == 0) break;
					total += n;
				}
				if (song->seek(std::min(song->duration() / 2, 2.0))) song->read(piece.data(), piece.size());
				if (song->seek(0.25)) song->read(piece.data(), piece.size());
			} catch (const std::exception&) {
			}
		}
	} catch (const std::exception&) {
	}
	return 0;
}
