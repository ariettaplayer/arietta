// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// What Arietta calls itself to the services it asks (the catalogue, the station directory,
// ListenBrainz): its name and version and, once the project has a public address, that address,
// which MusicBrainz asks of every program as a way to reach whoever makes it
// (`-DARIETTA_ADDRESS=...`, set in CMakeLists.txt). Nothing about the listener or the computer.
#include <QByteArray>

#ifndef ARIETTA_ADDRESS
#define ARIETTA_ADDRESS ""
#endif

inline QByteArray web_agent() {
	const QByteArray address = QByteArrayLiteral(ARIETTA_ADDRESS);
	return QByteArrayLiteral("Arietta/" ARIETTA_VERSION) + (address.isEmpty() ? QByteArrayLiteral(" (music player)") : " ( " + address + " )");
}
