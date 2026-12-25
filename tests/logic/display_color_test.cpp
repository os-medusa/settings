// SPDX-License-Identifier: BSD-3-Clause
#include <gtest/gtest.h>
#include <limits>
#include "cutefish/display/output_color.h"

namespace {
const std::string reply
    = R"json({"version":1,"instance":"A","generation":"18446744073709551615","revision":"2","outputs":[
{"id":"DP-A","supported":true,"requested":true,"active":false,"referenceWhite":250,"effectiveReferenceWhite":null,"scanoutBitsPerChannel":null,"targetPeakLuminance":800,"outputEncoding":"SDR"},
{"id":"DP-B","supported":true,"requested":true,"active":true,"referenceWhite":390,"effectiveReferenceWhite":330,"scanoutBitsPerChannel":10,"targetPeakLuminance":330,"outputEncoding":"BT.2020 RGB / ST 2084 (PQ)"}]})json";
}
TEST(DisplayColor, SelectsPhysicalOutputAndSeparatesRequestedFromActive)
{
    const auto a = cutefish::display::readOutputColorState(reply, "DP-A");
    ASSERT_TRUE(a);
    EXPECT_TRUE(a->requested);
    EXPECT_FALSE(a->active);
    EXPECT_EQ(a->scanoutBits, 0);
    EXPECT_EQ(a->effectiveWhite, 0);
    EXPECT_EQ(a->generation, std::numeric_limits<uint64_t>::max());
    const auto b = cutefish::display::readOutputColorState(reply, "DP-B");
    ASSERT_TRUE(b);
    EXPECT_TRUE(b->active);
    EXPECT_EQ(b->white, 390);
    EXPECT_EQ(b->effectiveWhite, 330);
    EXPECT_EQ(b->peak, 330);
    EXPECT_EQ(b->scanoutBits, 10);
}
TEST(DisplayColor, MalformedOldOrRemovedOutputNeverEnablesControls)
{
    EXPECT_FALSE(cutefish::display::readOutputColorState(reply, "DP-absent"));
    EXPECT_FALSE(cutefish::display::readOutputColorState("", "DP-A"));
    for (const auto *replacement : { "250.5", "null", "401", "-1" }) {
        auto broken = reply;
        broken.replace(broken.find("250"), 3, replacement);
        EXPECT_FALSE(cutefish::display::readOutputColorState(broken, "DP-A"));
    }
    auto old = reply;
    old.replace(old.find("1"), 1, "2");
    EXPECT_FALSE(cutefish::display::readOutputColorState(old, "DP-A"));
}
