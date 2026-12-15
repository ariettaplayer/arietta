// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// What Google Cast devices and AirPlay receivers send, and what anybody on the network can send
// as an answer to "who is there?" (multicast DNS): its first byte says which reader is given the
// rest.
#include "engine/airplay.h"
#include "engine/cast.h"
#include "engine/json_lite.h"
#include "engine/mdns.h"
#include "fuzz_common.h"

using namespace arietta;

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
	if (size == 0) return 0;
	const std::string s(fuzz::text(data + 1, size - 1));
	switch (data[0] % 7) {
	case 0: {
		Json v;
		if (parse_json(s, v)) {
			// What is read is written back as JSON that reads as the same.
			Json again;
			if (!parse_json(v.dump(), again) || again.dump() != v.dump()) __builtin_trap();
			(void)v["status"]["applications"].items.size();
		}
		break;
	}
	case 1: {
		CastMessage m;
		if (read_cast_message(s, m)) {
			CastMessage back;
			const std::string frame = cast_frame(m);
			if (!read_cast_message(std::string_view(frame).substr(4), back) || back.text != m.text || back.space != m.space) __builtin_trap();
		}
		break;
	}
	case 2: {
		MdnsAnswers answers;
		answers.read(s, "192.168.1.30");
		answers.read(s, "192.168.1.31");
		(void)answers.services({"_googlecast._tcp", "_raop._tcp"});
		break;
	}
	case 3: {
		CastDevice d;
		parse_cast_where(s, d);
		AirPlayDevice a;
		if (parse_airplay_where(s, a)) (void)a.takes_plain();
		break;
	}
	case 4: {
		RtspAnswer a;
		if (parse_rtsp_head(s, a)) {
			const std::string t = a.header("transport");
			(void)transport_value(t, "server_port");
			(void)transport_value(t, "control_port");
		}
		break;
	}
	case 5: {
		// What an Apple Lossless frame of the uncompressed kind is read as is written back the same.
		std::vector<int16_t> samples;
		if (alac_unframe(data + 1, size - 1, samples)) {
			const std::vector<uint8_t> again = alac_frame(samples.data(), samples.size() / 2);
			std::vector<int16_t> back;
			if (!alac_unframe(again.data(), again.size(), back) || back != samples) __builtin_trap();
		}
		break;
	}
	default: {
		// An answer's instance name, then its text, a line each.
		MdnsService service;
		service.kind = "_raop._tcp";
		service.address = "192.168.1.30";
		service.port = 7000;
		size_t from = 0;
		for (bool first = true; from <= s.size(); first = false) {
			size_t end = s.find('\n', from);
			if (end == std::string::npos) end = s.size();
			if (first) service.instance = s.substr(from, end - from);
			else service.txt.push_back(s.substr(from, end - from));
			from = end + 1;
		}
		const AirPlayDevice d = airplay_device_of(service);
		(void)d.takes_plain();
		(void)cast_device_of(service);
		break;
	}
	}
	return 0;
}
