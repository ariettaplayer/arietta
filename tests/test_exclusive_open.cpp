// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// Opening a device for Arietta alone, against drivers that do not do what they say.
#include <gtest/gtest.h>

#include <string>

#include "engine/exclusive_open.h"

using namespace arietta;

namespace {

// Opens with a driver made up by `says(form, timed)`; `tries` is every try in order ("0e" is form 0
// woken by the device, "1c" form 1 by the clock, "w" a wait).
struct Try {
	std::string tries;
	int waits_left = 0;
	template <class F>
	ExclusiveOpening open(size_t forms, bool by_clock, F says) {
		return open_exclusively(
		    forms, by_clock,
		    [&](size_t form, bool timed) {
			    tries += std::to_string(form) + (timed ? "c " : "e ");
			    return says(form, timed);
		    },
		    [&] {
			    if (waits_left == 0) return false;
			    --waits_left;
			    tries += "w ";
			    return true;
		    });
	}
};

using A = OpenAnswer;

}  // namespace

TEST(ExclusiveOpen, TheFirstFormTakenIsTheOne) {
	Try t;
	const ExclusiveOpening o = t.open(3, false, [](size_t, bool) { return A::Taken; });
	EXPECT_EQ(o.answer, A::Taken);
	EXPECT_EQ(o.form, 0u);
	EXPECT_FALSE(o.timed);
	EXPECT_EQ(t.tries, "0e ");
}

TEST(ExclusiveOpen, AFormRefusedGivesWayToTheNext) {
	Try t;
	const ExclusiveOpening o = t.open(4, false, [](size_t form, bool) { return form < 2 ? A::Format : A::Taken; });
	EXPECT_EQ(o.answer, A::Taken);
	EXPECT_EQ(o.form, 2u);
	EXPECT_EQ(t.tries, "0e 1e 2e ");

	Try none;
	none.waits_left = 5;
	EXPECT_EQ(none.open(3, false, [](size_t, bool) { return A::Format; }).answer, A::Format);
	EXPECT_EQ(none.tries, "0e 1e 2e ") << "a format refused is not waited for";
	EXPECT_EQ(Try{}.open(0, false, [](size_t, bool) { return A::Taken; }).answer, A::Format);
}

TEST(ExclusiveOpen, WhereWakingIsRefusedTheClockIsTried) {
	Try t;
	const ExclusiveOpening o = t.open(2, false, [](size_t, bool timed) { return timed ? A::Taken : A::Busy; });
	EXPECT_EQ(o.answer, A::Taken);
	EXPECT_EQ(o.form, 0u);
	EXPECT_TRUE(o.timed);
	EXPECT_EQ(t.tries, "0e 0c ");

	// By the clock the form is refused: the next form, again both ways.
	Try next;
	const ExclusiveOpening p = next.open(2, false, [](size_t form, bool timed) { return !timed ? A::Busy : form == 0 ? A::Format : A::Taken; });
	EXPECT_EQ(p.form, 1u);
	EXPECT_TRUE(p.timed);
	EXPECT_EQ(next.tries, "0e 0c 1e 1c ");
}

TEST(ExclusiveOpen, ADeviceThatNeverWakesIsOpenedByTheClockAtOnce) {
	Try t;
	const ExclusiveOpening o = t.open(2, true, [](size_t, bool) { return A::Taken; });
	EXPECT_TRUE(o.timed);
	EXPECT_EQ(t.tries, "0c ");
}

TEST(ExclusiveOpen, InUseIsWaitedForAndThenSaid) {
	Try t;
	t.waits_left = 5;
	int asked = 0;
	const ExclusiveOpening o = t.open(3, false, [&](size_t, bool) { return ++asked <= 4 ? A::Busy : A::Taken; });
	EXPECT_EQ(o.answer, A::Taken);
	EXPECT_FALSE(o.timed) << "free again, it is asked to wake Arietta as at first";
	EXPECT_EQ(t.tries, "0e 0c w 0e 0c w 0e ");

	Try others;      // another program has it
	EXPECT_EQ(others.open(3, false, [](size_t, bool) { return A::Busy; }).answer, A::Busy);
	EXPECT_EQ(others.tries, "0e 0c ") << "the other forms are not tried on a device in use";

	Try ever;
	ever.waits_left = 2;
	EXPECT_EQ(ever.open(1, false, [](size_t, bool) { return A::Busy; }).answer, A::Busy);
	EXPECT_EQ(ever.tries, "0e 0c w 0e 0c w 0e 0c ");
}

TEST(ExclusiveOpen, WhatNoOtherTryHelpsEndsIt) {
	Try t;
	t.waits_left = 5;
	EXPECT_EQ(t.open(3, false, [](size_t form, bool) { return form == 0 ? A::Format : A::Other; }).answer, A::Other);
	EXPECT_EQ(t.tries, "0e 1e ");
}

TEST(ExclusiveOpen, OnlyWhatAriettaJustClosedIsWaitedFor) {
	EXPECT_FALSE(wait_for_own_close(0, std::nullopt)) << "never closed by Arietta: another program has it";
	EXPECT_FALSE(wait_for_own_close(0, 1001));
	int all = 0, tries = 0;
	while (const auto ms = wait_for_own_close(tries, all)) {
		EXPECT_GT(*ms, 0);
		all += *ms;
		ASSERT_LT(++tries, 20);
	}
	EXPECT_EQ(all, 300);
}
