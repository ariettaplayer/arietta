// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// What players on the network describe themselves with and answer: anybody on the network can
// answer the question "who is there?" and name a document.
#include "engine/upnp.h"
#include "engine/xml_lite.h"
#include "fuzz_common.h"

using namespace arietta;

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
	const std::string s(fuzz::text(data, size));
	UpnpPlayer player;
	upnp_description_of(s, "http://192.168.1.20:8080/description.xml", player);
	xml_value(s, "RelTime");
	xml_value(s, "TrackURI");
	xml_unescape(s);
	upnp_kinds_in(s);
	upnp_seconds(s);
	return 0;
}
