// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Windows' masks of loudspeakers (channel_mask.h), checked on every system.
#include <gtest/gtest.h>

#include "engine/channel_mask.h"

using namespace arietta;

namespace {
ChannelLayout layout(std::initializer_list<Channel> channels) {
	ChannelLayout out{};
	size_t i = 0;
	for (Channel c : channels) out[i++] = c;
	return out;
}
}  // namespace

TEST(ChannelMask, TheBitsInTheirOrder) {
	// Windows' own 5.1 (KSAUDIO_SPEAKER_5POINT1_SURROUND) and 7.1.
	EXPECT_EQ(layout_of_mask(0x60F, 6), layout({Channel::FL, Channel::FR, Channel::FC, Channel::LFE, Channel::SL, Channel::SR}));
	EXPECT_EQ(layout_of_mask(0x63F, 8),
	          layout({Channel::FL, Channel::FR, Channel::FC, Channel::LFE, Channel::BL, Channel::BR, Channel::SL, Channel::SR}));
	// A mask with fewer bits than channels leaves the rest unnamed.
	EXPECT_EQ(layout_of_mask(0x3, 4), layout({Channel::FL, Channel::FR}));
	// Heights.
	EXPECT_EQ(layout_of_mask(0x3 | 0x1000 | 0x4000, 4), layout({Channel::FL, Channel::FR, Channel::TFL, Channel::TFR}));
}

TEST(ChannelMask, TheMaskOfALayout) {
	EXPECT_EQ(mask_of_layout(layout({Channel::FL, Channel::FR}), 2), 0x3u);
	EXPECT_EQ(mask_of_layout(layout({Channel::Mono}), 1), 0x4u);
	EXPECT_EQ(mask_of_layout(layout({Channel::FL, Channel::FR, Channel::FC, Channel::LFE, Channel::BL, Channel::BR}), 6), 0x3Fu);
	// What a mask cannot say: another order, a channel without a name, a name twice.
	EXPECT_EQ(mask_of_layout(layout({Channel::FR, Channel::FL}), 2), 0u);
	EXPECT_EQ(mask_of_layout(layout({Channel::FL, Channel::Unknown}), 2), 0u);
	EXPECT_EQ(mask_of_layout(layout({Channel::FL, Channel::FL}), 2), 0u);
	// Every usual mask comes back as itself.
	for (uint32_t n = 1; n <= 8; ++n) EXPECT_EQ(mask_of_layout(layout_of_mask(usual_mask(n), n), n), usual_mask(n)) << n;
}

// The report says the mask a driver gave, and that it gave none where it did not (the usual one
// filled in was shown as the driver's own).
TEST(ChannelMask, InWordsAsTheFormatGaveIt) {
	EXPECT_EQ(mask_words(2, 0x3), "2 channels (mask 0x3)");
	EXPECT_EQ(mask_words(6, 0x60f), "6 channels (mask 0x60f)");
	EXPECT_EQ(mask_words(2, 0), "2 channels (no mask; taken as 0x3)");
	EXPECT_EQ(mask_words(6, 0), "6 channels (no mask; taken as 0x60f)");
	EXPECT_EQ(mask_words(12, 0), "12 channels (no mask)");
}
