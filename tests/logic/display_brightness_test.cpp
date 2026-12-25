// SPDX-License-Identifier: BSD-3-Clause
#include <gtest/gtest.h>
#include "pages/display/brightnessstate.h"

using settings::BrightnessState;

TEST(DisplayBrightness, DelayedEditCannotAddressAnotherDisplayOrSurviveSwitchingBack)
{
    BrightnessState s;
    s.select("eDP-1");
    s.observe(75);
    ASSERT_TRUE(s.edit(50));
    s.select("DP-1");
    s.observe(30);
    EXPECT_FALSE(s.take());
    s.select("eDP-1");
    s.observe(75);
    EXPECT_FALSE(s.take());
}

TEST(DisplayBrightness, RequiresKnownReadableBrightnessAndDropsQueuedWriteOnLoss)
{
    BrightnessState s;
    s.select("eDP-1");
    for (const auto invalid : {std::optional<int>(), std::optional(-1), std::optional(101)}) {
        s.observe(70);
        ASSERT_TRUE(s.edit(20));
        s.observe(invalid);
        EXPECT_FALSE(s.value());
        EXPECT_FALSE(s.edit(38));
        EXPECT_FALSE(s.take());
    }
    s.observe(0); // Core can legitimately return 0 for a DDC monitor.
    EXPECT_TRUE(s.value().has_value());
    EXPECT_FALSE(s.edit(0)); // The Settings slider still starts at 1.
    s.select("");
    EXPECT_FALSE(s.value());
    s.observe(10);
    EXPECT_FALSE(s.edit(20));
}

TEST(DisplayBrightness, OnlyTheLastUserEditIsSentOnceAndReadbackDoesNotWrite)
{
    BrightnessState s;
    s.select("eDP-1");
    s.observe(40);
    EXPECT_FALSE(s.take());
    ASSERT_TRUE(s.edit(50));
    ASSERT_TRUE(s.edit(65));
    EXPECT_FALSE(s.select("eDP-1"));
    s.observe(45);
    EXPECT_EQ(s.take(), (BrightnessState::Write{"eDP-1", 65}));
    EXPECT_FALSE(s.take());
}
