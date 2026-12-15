// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The sample types of ASIO®'s interface (asio.h's ASIOSampleType) that the ASIO output writes,
// and how a channel of the ring's samples becomes one of them. Pure, so it is built and tested on
// every system; the output itself is Windows' (asio_output.h). ASIO is a registered trademark of
// Steinberg Media Technologies GmbH.
#include <cstddef>
#include <cstdint>

namespace arietta {

enum class AsioSample {
	Unknown,
	Int16LSB, Int24LSB, Int32LSB, Float32LSB, Float64LSB, Int32LSB16, Int32LSB18, Int32LSB20, Int32LSB24,
	Int16MSB, Int24MSB, Int32MSB, Float32MSB, Float64MSB, Int32MSB16, Int32MSB18, Int32MSB20, Int32MSB24,
	DsdMSB1, DsdLSB1,
};

AsioSample asio_sample_of(int32_t type);              // ASIO's number for it; Unknown for one not written
int32_t asio_type_of(AsioSample s);                   // and back (tests, the stand-in driver)
const char* asio_sample_name(AsioSample s);           // "S32_LE", "S24_3BE", "S20 in 32 bits, LE", "F32_LE", "DSD, first bit at the top"
unsigned asio_sample_bytes(AsioSample s);             // in the driver's buffer (DSD: a byte of eight samples)
unsigned asio_sample_bits(AsioSample s);              // the bits of an integer sample it carries; 0 for float and DSD
bool asio_sample_float(AsioSample s);
bool asio_sample_dsd(AsioSample s);

// One channel's samples from the ring's form into the driver's buffer. `in` points at the
// channel's first sample in interleaved frames `stride` bytes apart: 32-bit little-endian
// integers with the audio at the top, or (`ring_float`) 32-bit little-endian floats, or for DSD
// the canonical bytes (one a frame, the first bit at the top). `frames` of them go to `out` in the
// driver's type: integers keep their top bits (each type is given as many bits as it carries:
// the player and the volume stage have brought the audio to those), floats are exact for
// integers of 24 bits or fewer (doubles for all 32), DSD has its bits turned round for a driver
// that wants the first in the lowest bit.
void asio_put_channel(AsioSample s, const uint8_t* in, size_t stride, bool ring_float, size_t frames, uint8_t* out);

}  // namespace arietta
