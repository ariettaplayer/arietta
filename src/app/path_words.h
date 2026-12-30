// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The words of the signal path in the window's language, made from what the engine hands over as facts (engine/phrase.h)
// and never by taking its English line apart. In English they are the engine's own, but for "48 kHz" where it says
// "48.0 kHz". What has no words here (from an endpoint of a later release, say) is shown in the engine's English.
#include <QCoreApplication>
#include <QString>

#include "engine/audio_format.h"
#include "engine/phrase.h"

class PathWords {
	Q_DECLARE_TR_FUNCTIONS(PathWords)
public:
	// One stage, one reason, one part of the way.
	static QString of(const arietta::Fact& said);
	// The whole way from Arietta to the device.
	static QString of(const arietta::WayFacts& way);
	// The file: "FLAC · 16-bit / 44.1 kHz · 2 ch".
	static QString file(const std::string& codec, const arietta::AudioFormat& format);
};
