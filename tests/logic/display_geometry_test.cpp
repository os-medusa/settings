// SPDX-License-Identifier: BSD-3-Clause

#include <array>

#include <gtest/gtest.h>

#include "pages/display/displaygeometry.h"

using namespace settings::displaygeometry;

TEST(DisplayGeometry, UsesFractionalScaleAndRotatedPixelDimensions)
{
    EXPECT_EQ(logicalSize(1920, 1080, 120, 0), (Size{1920, 1080}));
    EXPECT_EQ(logicalSize(1920, 1080, 150, 1), (Size{864, 1536}));
    EXPECT_EQ(logicalSize(1920, 1080, 180, 2), (Size{1280, 720}));
    EXPECT_EQ(logicalSize(1920, 1080, 240, 3), (Size{540, 960}));
    EXPECT_EQ(logicalSize(1366, 768, 150, 0), (Size{1093, 615}));
    EXPECT_EQ(logicalSize(1920, 1080, 0, 0), Size{});
}

TEST(DisplayGeometry, SnapsToANonPrimaryNeighbourAndShowsTheGuides)
{
    const std::array<Rect, 3> monitors{{{{0, 0}, {1000, 800}},
                                        {{1000, 100}, {1200, 650}},
                                        {{0, 800}, {800, 600}}}};
    const auto drop = snap(monitors, 2, {2180, 128}, 0.25);
    ASSERT_TRUE(drop);
    EXPECT_EQ(drop->position, (Point{2200, 125}));
    EXPECT_TRUE(drop->edge.vertical);
    EXPECT_EQ(drop->edge.coordinate, 2200);
    ASSERT_TRUE(drop->alignment);
    EXPECT_FALSE(drop->alignment->vertical);
    EXPECT_EQ(drop->alignment->coordinate, 425);
}

TEST(DisplayGeometry, TopBottomAndCentreAlignmentsAllowNegativeCoordinates)
{
    const std::array<Rect, 2> monitors{{{{0, 0}, {1200, 800}}, {{1200, 0}, {900, 600}}}};
    for (int y : {0, 100, 200}) {
        const auto drop = snap(monitors, 1, {-886, y + 6}, 0.25);
        ASSERT_TRUE(drop);
        EXPECT_EQ(drop->position, (Point{-900, y}));
        ASSERT_TRUE(drop->alignment);
        EXPECT_EQ(drop->alignment->coordinate, 4 * y);
    }
    const auto above = snap(monitors, 1, {153, -590}, 0.25);
    ASSERT_TRUE(above);
    EXPECT_EQ(above->position, (Point{150, -600}));
}

TEST(DisplayGeometry, RejectsOverlapAndOrphanedScreens)
{
    const std::array<Rect, 3> monitors{{{{0, 0}, {1000, 800}},
                                        {{1000, 0}, {1000, 800}},
                                        {{2000, 0}, {1000, 800}}}};
    EXPECT_FALSE(snap(monitors, 1, {0, -800}, 0.2)); // Screen 3 would be detached.
    EXPECT_FALSE(snap(monitors, 2, {1000, 0}, 0.2)); // Screen 2 already occupies this position.
    EXPECT_FALSE(snap(monitors, 2, {-3000, -2000}, 0.2));
    EXPECT_TRUE(snap(monitors, 2, {1000, -800}, 0.2));
    EXPECT_TRUE(overlaps(monitors[0], Rect{{950, 0}, {100, 100}}));
    EXPECT_FALSE(overlaps(monitors[0], monitors[1]));
}

TEST(DisplayGeometry, ExactTreeDoesNotDependOnTabOrder)
{
    const std::array<Rect, 3> monitors{{{{0, 0}, {1000, 800}},
                                        {{1000, -600}, {800, 600}},
                                        {{1000, 0}, {1200, 800}}}};
    const auto tree = placementTree(monitors, 0);
    ASSERT_TRUE(tree);
    ASSERT_EQ(tree->size(), 2u);
    EXPECT_EQ((*tree)[0].display, 2u);
    EXPECT_EQ((*tree)[0].parent, 0u);
    EXPECT_EQ((*tree)[1].display, 1u);
    EXPECT_EQ((*tree)[1].parent, 2u);
    EXPECT_EQ((*tree)[1].side, Side::Top);
    EXPECT_EQ((*tree)[1].offset, 0);
    EXPECT_FALSE(placementTree(monitors, 3));
}
