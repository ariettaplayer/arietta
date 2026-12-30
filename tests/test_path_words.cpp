// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// The words of the signal path in the window's languages (src/app/path_words.h): every phrase of the engine, in every form.
#include "app/path_words.h"
#include "app/languages.h"
#include "phrases.h"

#include <gtest/gtest.h>

#include <QLocale>
#include <QRegularExpression>

#include <array>
#include <iostream>
#include <set>

using namespace arietta;

namespace {

// The engine writes "48.0 kHz", the window "48 kHz" (as the line about the file always did).
QString as_the_window_has_it(const std::string& english) { return QString::fromStdString(english).replace(QStringLiteral(".0 kHz"), QStringLiteral(" kHz")); }

// The words of a text, without what is the same in every language: names, formats and settings.
std::set<QString> words_of(QString text, const Fact& fact) {
	for (const std::string& name : fact.names)
		if (!name.empty()) text.replace(QString::fromStdString(name), QStringLiteral(" "));
	std::set<QString> words;
	static const QRegularExpression word(QStringLiteral("\\p{L}[\\p{L}'\u2019-]*"));
	for (auto it = word.globalMatch(text.toLower()); it.hasNext();) words.insert(it.next().captured());
	return words;
}

// English words that are the same in both other languages, or in one of them.
const std::set<QString> kShared[2] = {
    {"arietta", "dsd", "pcm", "ffmpeg", "khz", "hz", "db", "mhz", "dither", "crossfeed", "s", "rubber", "band", "dop", "bluetooth", "alsa", "windows", "asio", "filter", "modulator", "samples", "limiter", "softvol", "plugin", "dmix", "jack", "kernel",
     "streaming", "audio", "in", "an", "format", "software", "stereo", "mono", "dts", "dolby", "digital", "audioconvert", "graph", "filter-graph", "noise", "method", "u", "le", "be", "atmos", "de-emphasis", "pre-emphasis", "bit", "bits", "rate", "receiver"},
    {"arietta", "dsd", "pcm", "ffmpeg", "khz", "hz", "db", "mhz", "dither", "crossfeed", "s", "rubber", "band", "dop", "bluetooth", "alsa", "windows", "asio", "modulator", "limiter", "softvol", "dmix", "jack", "kernel", "bit-perfect", "format", "stereo",
     "mono", "float", "surround", "dts", "dolby", "digital", "audioconvert", "graph", "filter-graph", "filter", "noise", "method", "u", "le", "be", "atmos", "de-emphasis", "a", "i", "do", "to"}};

struct InLanguage {
	Languages languages{QStringLiteral("en")};
	~InLanguage() { languages.choose(QStringLiteral("en")); }
};

}  // namespace

// A new phrase fails here until it has an example, and until the example has words in every language.
TEST(PathWords, EverythingSaidOfTheWayHasWordsInEveryLanguage) {
	InLanguage in;
	const std::vector<Fact> all = example_facts();
	std::set<Phrase> seen;
	for (const Fact& fact : all) seen.insert(fact.phrase);
	for (int p = 1; p < (int)Phrase::Count; ++p) EXPECT_TRUE(seen.contains((Phrase)p)) << "phrase " << p << " has no example in tests/phrases.h";

	const bool print = qEnvironmentVariableIsSet("ARIETTA_TEST_PRINT_WORDS");
	for (const Fact& fact : all) {
		SCOPED_TRACE(fact.words);
		ASSERT_FALSE(fact.words.empty());
		in.languages.choose(QStringLiteral("en"));
		EXPECT_EQ(PathWords::of(fact), as_the_window_has_it(fact.words));
		const std::set<QString> english = words_of(QString::fromStdString(fact.words), fact);
		std::array<QString, 2> here;
		for (int l = 0; l < 2; ++l) {
			const QString code = l == 0 ? QStringLiteral("de") : QStringLiteral("hr");
			SCOPED_TRACE(code.toStdString());
			in.languages.choose(code);
			const QString text = here[l] = PathWords::of(fact);
			EXPECT_FALSE(text.trimmed().isEmpty());
			if (print) std::cout << code.toStdString() << ": " << text.toStdString() << "\n";
			// Whole: no place left unfilled, no bracket left open, nothing doubled.
			static const QRegularExpression place(QStringLiteral("%[0-9n]"));
			EXPECT_FALSE(text.contains(place)) << text.toStdString();
			EXPECT_EQ(text.count(QLatin1Char('(')), text.count(QLatin1Char(')'))) << text.toStdString();
			EXPECT_FALSE(text.contains(QStringLiteral("  ")) || text.contains(QStringLiteral(", ,")) || text.contains(QStringLiteral("()")) || text.contains(QStringLiteral(" ,"))) << text.toStdString();
			// Its names are in it, but for the crossfeed's strength and layouts with words of their own.
			for (const std::string& name : fact.names)
				if (!name.empty() && fact.phrase != Phrase::Crossfed && name != "quad" && !(name == "stereo" || name == "mono")) EXPECT_TRUE(text.contains(QString::fromStdString(name))) << text.toStdString();
			// A comma in its numbers, and no word of the English left.
			static const QRegularExpression point(QStringLiteral("[0-9]\\.[0-9]"));
			QString numbers = text;
			for (const std::string& name : fact.names) numbers.replace(QString::fromStdString(name), QString());
			EXPECT_FALSE(numbers.contains(point)) << text.toStdString();
			for (const QString& word : words_of(text, fact))
				if (word.size() > 1) EXPECT_TRUE(!english.contains(word) || kShared[l].contains(word)) << "\"" << word.toStdString() << "\" in: " << text.toStdString();
		}
		if (fact.words.find("kHz") == std::string::npos || fact.phrase != Phrase::PcmTo) EXPECT_NE(here[0], here[1]);      // (only a rate, where the device is not known yet)
	}
}

// What an Arietta of a later release says of its device, which has no words here: its own, not nothing.
TEST(PathWords, WhatIsNotKnownKeepsItsOwnWords) {
	InLanguage in;
	in.languages.choose(QStringLiteral("hr"));
	EXPECT_EQ(PathWords::of(Fact("something of a later release")), QStringLiteral("something of a later release"));
	Fact beyond("said by a later one");
	beyond.phrase = (Phrase)60000;
	EXPECT_EQ(PathWords::of(beyond), QStringLiteral("said by a later one"));
	// Nor does one that came without its numbers and names end anything.
	for (int p = 1; p < (int)Phrase::Count; ++p) {
		Fact bare("bare");
		bare.phrase = (Phrase)p;
		EXPECT_FALSE(PathWords::of(bare).isEmpty()) << p;
	}
	// A name with a place in it is a name.
	EXPECT_EQ(PathWords::of(fact(Phrase::FewerBits, {16, 24}, {"%2 %3"})), QStringLiteral("u format uređaja %2 %3 stane 16 od 24 bita"));
}

TEST(PathWords, TheWholeWayInOneLine) {
	InLanguage in;
	WayFacts exact;
	exact.head = fact(Phrase::BitPerfect, {44100}, {"Example DAC", "S32LE"});
	exact.how = fact(Phrase::Direct);
	exact.then = fact(Phrase::OwnControl, {-12, -12, 0});
	WayFacts shared;
	shared.head = fact(Phrase::PcmTo, {44100}, {"Example DAC"});
	shared.changes = {fact(Phrase::SystemResamples, {44100, 48000}), fact(Phrase::DeviceVolume, {0.5, 0.5}), fact(Phrase::SharedWith, {}, {"Example Browser"})};
	shared.unknown = {fact(Phrase::DeviceFormat), fact(Phrase::DeviceRate)};
	shared.how = fact(Phrase::WindowsShared);
	WayFacts there = exact;
	there.then = {};
	there.endpoint = "Study";
	WayFacts nothing_yet;
	nothing_yet.endpoint = "Study";
	EXPECT_TRUE(nothing_yet.told());
	struct {
		const char* language;
		const char* exact;
		const char* shared;
		const char* there;
		const char* nothing_yet;
	} const all[] = {
	    {"en", nullptr, nullptr, nullptr, nullptr},
	    {"de", "bitgenau an Example DAC (44,1 kHz, S32LE) (direkt und exklusiv, kein Audiosystem dazwischen); danach der eigene Lautstärkeregler des Geräts bei -12,0 dB",
	     "44,1 kHz an Example DAC; nicht bitgenau: vom Audiosystem umgerechnet, von 44,1 kHz auf 48 kHz; Gerätelautstärke -6,0 dB, per Software; geteilt mit Example Browser; noch nicht geprüft: das Geräteformat, die Rate des Geräts (über die Audio-Engine von "
	     "Windows, geteilt)",
	     "bitgenau an Example DAC (44,1 kHz, S32LE) (direkt und exklusiv, kein Audiosystem dazwischen); an Ariettas Endpunkt „Study“ über das Netzwerk, jedes Byte bei der Ankunft geprüft", "über das Netzwerk an Ariettas Endpunkt „Study“, jedes Byte bei der Ankunft geprüft"},
	    {"hr", "bit-perfect na izlaz Example DAC (44,1 kHz, S32LE) (izravno, zaobilazi zvučni sustav OS-a); zatim vlastita glasnoća uređaja na -12,0 dB",
	     "44,1 kHz na izlaz Example DAC; nije bit-perfect: zvučni sustav ga preračunava s 44,1 kHz na 48 kHz; glasnoća uređaja -6,0 dB, softverski; dijeli se s: Example Browser; još nije provjereno: format uređaja, frekvencija uređaja (kroz zvučni mehanizam "
	     "Windowsa, dijeljeno)",
	     "bit-perfect na izlaz Example DAC (44,1 kHz, S32LE) (izravno, zaobilazi zvučni sustav OS-a); na Ariettinoj krajnjoj točki „Study“, mrežom, svaki se bajt provjerava pri dolasku",
	     "mrežom do Ariettine krajnje točke „Study“, svaki se bajt provjerava pri dolasku"}};
	for (const auto& said : all) {
		SCOPED_TRACE(said.language);
		in.languages.choose(QString::fromLatin1(said.language));
		const auto check = [](const WayFacts& way, const char* words) {
			// (A minus sign is the language's own.)
			EXPECT_EQ(PathWords::of(way).replace(QChar(0x2212), QLatin1Char('-')), words == nullptr ? as_the_window_has_it(in_english(way)) : QString::fromUtf8(words));
		};
		check(exact, said.exact);
		check(shared, said.shared);
		check(there, said.there);
		check(nothing_yet, said.nothing_yet);
	}
}

TEST(PathWords, TheFile) {
	InLanguage in;
	AudioFormat cd;
	cd.kind = SampleKind::PCM;
	cd.pcm = PcmFormat::S16;
	cd.bits = 16;
	cd.rate = 44100;
	cd.channels = 2;
	AudioFormat lossy = cd;
	lossy.pcm = PcmFormat::F32;
	lossy.bits = 32;
	lossy.rate = 48000;
	AudioFormat wide = cd;
	wide.bits = 24;
	wide.pcm = PcmFormat::S32;
	wide.rate = 96000;
	wide.channels = 6;
	AudioFormat dsd;
	dsd.kind = SampleKind::DSD;
	dsd.rate = 2822400;
	dsd.channels = 2;
	AudioFormat quad = wide;
	quad.channels = 4;
	AudioFormat coded = cd;
	coded.kind = SampleKind::Coded;
	coded.coding = Coding::Eac3;
	coded.coded_rate = 48000;
	coded.coded_channels = 6;
	coded.objects = true;
	const std::array<AudioFormat, 6> all{cd, lossy, wide, dsd, quad, coded};
	const char* const de[] = {"X · 16 Bit / 44,1 kHz · 2 Kan.", "X · 32 Bit Gleitkomma / 48 kHz · 2 Kan.", "X · 24 Bit / 96 kHz · 6 Kan. (als 5.1 genommen)", "X · DSD64 · 2,8224 MHz · 2 Kan.", "X · 24 Bit / 96 kHz · 4 Kan. (als Quadro genommen)",
	                          "X · Dolby Digital Plus · 48 kHz · 6 Kan., mit Atmos"};
	const char* const hr[] = {"X · 16 bita / 44,1 kHz · 2 kan.", "X · 32 bita, float / 48 kHz · 2 kan.", "X · 24 bita / 96 kHz · 6 kan. (kao 5.1)", "X · DSD64 · 2,8224 MHz · 2 kan.", "X · 24 bita / 96 kHz · 4 kan. (kao kvadro)",
	                          "X · Dolby Digital Plus · 48 kHz · 6 kan., s Atmos"};
	for (size_t i = 0; i < all.size(); ++i) {
		in.languages.choose(QStringLiteral("en"));
		EXPECT_EQ(PathWords::file("X", all[i]), QStringLiteral("X · ") + QString::fromStdString(all[i].describe()));
		in.languages.choose(QStringLiteral("de"));
		EXPECT_EQ(PathWords::file("X", all[i]), QString::fromUtf8(de[i]));
		in.languages.choose(QStringLiteral("hr"));
		EXPECT_EQ(PathWords::file("X", all[i]), QString::fromUtf8(hr[i]));
	}
}
