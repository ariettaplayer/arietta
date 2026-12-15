// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Files of game music for the tests, written byte by byte (game_music.h).
#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

#include "test_files.h"

namespace game_music_files {

using test_files::Bytes;

inline void put16(Bytes& b, unsigned v) {
	b.push_back((uint8_t)v);
	b.push_back((uint8_t)(v >> 8));
}
inline void put32(Bytes& b, uint32_t v) {
	for (int i = 0; i < 4; ++i) b.push_back((uint8_t)(v >> (8 * i)));
}
inline void put_text(Bytes& b, const std::string& s) {
	b.insert(b.end(), s.begin(), s.end());
	b.push_back(0);
}

// The period of the NES's first square wave for a pitch: the processor's clock / (16 (t + 1)).
inline unsigned nes_period(double hz) { return (unsigned)(1789773.0 / (16.0 * hz) - 0.5); }
inline double nes_pitch(unsigned period) { return 1789773.0 / (16.0 * (period + 1)); }

struct NsfeSong {
	double hz;          // the square wave it plays, for ever
	std::string title;  // "" for none
	int time_ms;        // -1: not said
	int fade_ms;        // -1: not said
};

// A program for the NES's processor, to be loaded at 0x8000, whose start (0x8000) for song N sets
// the first square wave going at the Nth pitch, at full volume and with its length counter held,
// and whose call every frame (0x801D) does nothing.
inline Bytes nes_program(const std::vector<double>& pitches) {
	const unsigned n = (unsigned)pitches.size();
	const unsigned lo = 0x801E, hi = 0x801E + n;
	const uint8_t code[] = {
		0xAA,                                // TAX            (A: the song, from 0)
		0xA9, 0x0F, 0x8D, 0x15, 0x40,        // LDA #$0F; STA $4015: the channels on
		0xA9, 0xBF, 0x8D, 0x00, 0x40,        // LDA #$BF; STA $4000: half duty, length held, volume 15
		0xA9, 0x00, 0x8D, 0x01, 0x40,        // LDA #$00; STA $4001: no sweep
		0xBD, (uint8_t)lo, (uint8_t)(lo >> 8), 0x8D, 0x02, 0x40,   // LDA lo,X; STA $4002
		0xBD, (uint8_t)hi, (uint8_t)(hi >> 8), 0x8D, 0x03, 0x40,   // LDA hi,X; STA $4003
		0x60,                                // RTS            (the start ends)
		0x60,                                // RTS            (every frame: nothing)
	};
	Bytes data(code, code + sizeof code);
	for (double hz : pitches) data.push_back((uint8_t)nes_period(hz));
	for (double hz : pitches) data.push_back((uint8_t)(((nes_period(hz) >> 8) & 7) | 0x08));
	return data;
}

// An NSF file (the NES's sound format as it began: names of the game only, no lengths) of
// `nes_program`.
inline Bytes nsf(const std::vector<double>& pitches, const std::string& game = "Made Up Game", const std::string& author = "A Composer",
                 const std::string& copyright = "1991 Nobody") {
	Bytes out = {'N', 'E', 'S', 'M', 0x1A, 1, (uint8_t)pitches.size(), 1};
	put16(out, 0x8000);   // where the program goes
	put16(out, 0x8000);   // the start of a song
	put16(out, 0x801D);   // what is called every frame
	for (const std::string* t : {&game, &author, &copyright}) {
		Bytes field(32, 0);
		std::copy_n(t->begin(), std::min<size_t>(t->size(), 31), field.begin());
		out.insert(out.end(), field.begin(), field.end());
	}
	put16(out, 16639);    // a frame of NTSC, in microseconds
	out.insert(out.end(), 8, 0);   // no banks
	put16(out, 19997);    // and of PAL
	out.insert(out.end(), {0, 0, 0, 0, 0, 0});   // NTSC, no further sound chips
	const Bytes data = nes_program(pitches);
	out.insert(out.end(), data.begin(), data.end());
	return out;
}

// An NSFe file (the NES's sound format, with names and lengths) of `nes_program`: the game's
// names, each song's title, length and fade.
inline Bytes nsfe(const std::vector<NsfeSong>& songs, const std::string& game = "Made Up Game", const std::string& author = "A Composer",
                  const std::string& copyright = "1991 Nobody") {
	const unsigned n = (unsigned)songs.size();
	std::vector<double> pitches;
	for (const NsfeSong& s : songs) pitches.push_back(s.hz);
	const Bytes data = nes_program(pitches);

	Bytes out = {'N', 'S', 'F', 'E'};
	const auto chunk = [&](const char* id, const Bytes& body) {
		put32(out, (uint32_t)body.size());
		out.insert(out.end(), id, id + 4);
		out.insert(out.end(), body.begin(), body.end());
	};
	Bytes info;
	put16(info, 0x8000);   // where the program goes
	put16(info, 0x8000);   // the start of a song
	put16(info, 0x801D);   // what is called every frame
	info.push_back(0);     // NTSC
	info.push_back(0);     // no further sound chips
	info.push_back((uint8_t)n);
	info.push_back(0);     // the first song first
	chunk("INFO", info);
	chunk("DATA", data);
	Bytes auth;
	put_text(auth, game);
	put_text(auth, author);
	put_text(auth, copyright);
	put_text(auth, "A Ripper");
	chunk("auth", auth);
	Bytes labels, times, fades;
	for (const NsfeSong& s : songs) {
		put_text(labels, s.title);
		put32(times, (uint32_t)s.time_ms);
		put32(fades, (uint32_t)s.fade_ms);
	}
	chunk("tlbl", labels);
	chunk("time", times);
	chunk("fade", fades);
	chunk("NEND", {});
	return out;
}

// The pitch of the SN76489's tones: its clock / (32 N).
constexpr double kSnClock = 3579545.0;
inline unsigned sn_divider(double hz) { return (unsigned)(kSnClock / (32.0 * hz) + 0.5); }
inline double sn_pitch(unsigned n) { return kSnClock / (32.0 * n); }

// A VGM file (version 1.50) for the SN76489 (the sound chip of Sega's Master System): the first
// tone at `intro_hz` for half a second, then (where the loop begins if `loop`) a second at
// `loop_hz`. A GD3 tag with the song's, the game's and the composer's names and a date.
inline Bytes vgm(double intro_hz, double loop_hz, bool loop, const std::string& title = "Made Up Tune") {
	Bytes commands;
	const auto tone = [&](double hz) {
		const unsigned n = sn_divider(hz);
		commands.insert(commands.end(), {0x50, (uint8_t)(0x80 | (n & 0x0F)), 0x50, (uint8_t)((n >> 4) & 0x3F)});
	};
	const auto wait = [&](unsigned samples) { commands.insert(commands.end(), {0x61, (uint8_t)samples, (uint8_t)(samples >> 8)}); };
	tone(intro_hz);
	commands.insert(commands.end(), {0x50, 0x90});   // the first tone at full volume
	wait(22050);
	const size_t loop_at = 0x40 + commands.size();
	tone(loop_hz);
	wait(44100);
	commands.push_back(0x66);   // the end

	Bytes gd3_text;
	const auto wide = [&](const std::string& s) {
		for (char c : s) put16(gd3_text, (unsigned char)c);
		put16(gd3_text, 0);
	};
	for (const std::string& s : {title, std::string(), std::string("Made Up Game"), std::string(), std::string("Sega Master System"), std::string(), std::string("A Composer"),
	                             std::string(), std::string("1987/04/01"), std::string("A Ripper"), std::string("A note")})
		wide(s);

	Bytes out(0x40, 0);
	out.insert(out.end(), commands.begin(), commands.end());
	const size_t gd3_at = out.size();
	out.insert(out.end(), {'G', 'd', '3', ' '});
	put32(out, 0x100);
	put32(out, (uint32_t)gd3_text.size());
	out.insert(out.end(), gd3_text.begin(), gd3_text.end());

	const auto set32 = [&](size_t at, uint32_t v) {
		for (int i = 0; i < 4; ++i) out[at + (size_t)i] = (uint8_t)(v >> (8 * i));
	};
	out[0] = 'V', out[1] = 'g', out[2] = 'm', out[3] = ' ';
	set32(0x04, (uint32_t)(out.size() - 4));
	set32(0x08, 0x150);
	set32(0x0C, (uint32_t)kSnClock);
	set32(0x14, (uint32_t)(gd3_at - 0x14));
	set32(0x18, 22050 + 44100);
	set32(0x1C, loop ? (uint32_t)(loop_at - 0x1C) : 0);
	set32(0x20, loop ? 44100 : 0);
	set32(0x24, 60);
	out[0x28] = 0x09, out[0x29] = 0x00, out[0x2A] = 16;   // the noise's feedback and register width
	set32(0x34, 0x40 - 0x34);
	return out;
}

// An SPC file (the Super Nintendo's sound, a picture of its sound processor's memory) of
// nothing but silence, with an ID666 tag in text: the song's and the game's names, how many
// seconds to play and how long to fade.
inline Bytes spc(const std::string& title, int seconds, int fade_ms) {
	Bytes out(0x10200, 0);
	const std::string head = "SNES-SPC700 Sound File Data v0.30";
	std::copy(head.begin(), head.end(), out.begin());
	out[0x21] = 26, out[0x22] = 26;
	out[0x23] = 26;   // it has a tag
	out[0x24] = 30;
	const auto field = [&](size_t at, size_t size, const std::string& s) { std::copy(s.begin(), s.begin() + (std::ptrdiff_t)std::min(size, s.size()), out.begin() + (std::ptrdiff_t)at); };
	field(0x2E, 32, title);
	field(0x4E, 32, "Made Up Game");
	field(0x6E, 16, "A Ripper");
	field(0x9E, 11, "04/01/1992");
	field(0xA9, 3, std::to_string(seconds));
	field(0xAC, 5, std::to_string(fade_ms));
	field(0xB1, 32, "A Composer");
	return out;
}

}  // namespace game_music_files
