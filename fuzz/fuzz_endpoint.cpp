// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// What an endpoint of Arietta's own and the Arietta that plays to it send each other
// (engine/endpoint_protocol.h): its first byte says the kind of message, the rest is its body,
// read as each side reads it. What reads as a format, the abilities of an output, a path or a
// state is written again and must read as the same.
#include "engine/endpoint_protocol.h"
#include "fuzz_common.h"

using namespace arietta;

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
	if (size == 0) return 0;
	const auto kind = (endpoint::Kind)data[0];
	endpoint::read_any(kind, data + 1, size - 1);
	wire::Reader r(data + 1, size - 1);
	switch (data[0] % 4) {
	case 0: {
		AudioFormat f;
		if (endpoint::take(r, f)) {
			wire::Writer w;
			endpoint::put(w, f);
			wire::Reader again(w.data());
			AudioFormat back;
			if (!endpoint::take(again, back) || !back.same_stream_format(f) || back.bits != f.bits) __builtin_trap();
		}
		break;
	}
	case 1: {
		DeviceCaps c;
		if (endpoint::take(r, c)) {
			wire::Writer w;
			endpoint::put(w, c);
			wire::Reader again(w.data());
			DeviceCaps back;
			if (!endpoint::take(again, back) || back.rates != c.rates || back.name != c.name || back.layouts.size() != c.layouts.size()) __builtin_trap();
		}
		break;
	}
	case 2: {
		OutputPath p;
		if (endpoint::take(r, p)) {
			wire::Writer w;
			endpoint::put(w, p);
			wire::Reader again(w.data());
			OutputPath back;
			if (!endpoint::take(again, back) || back.text != p.text || back.exact != p.exact || back.way != p.way) __builtin_trap();
		}
		break;
	}
	default: {
		endpoint::Status s;
		if (endpoint::take(r, s)) {
			wire::Writer w;
			endpoint::put(w, s);
			wire::Reader again(w.data());
			endpoint::Status back;
			if (!endpoint::take(again, back) || back.received != s.received || back.error != s.error) __builtin_trap();
		}
		break;
	}
	}
	return 0;
}
