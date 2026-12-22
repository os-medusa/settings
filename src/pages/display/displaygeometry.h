// SPDX-License-Identifier: BSD-3-Clause

#pragma once

#include <cstddef>
#include <optional>
#include <span>
#include <vector>

namespace settings::displaygeometry {

struct Point
{
    int x = 0;
    int y = 0;
    bool operator==(const Point&) const = default;
};

struct Size
{
    int width = 0;
    int height = 0;
    bool operator==(const Size&) const = default;
};

struct Rect
{
    Point position;
    Size size;
    int right() const { return position.x + size.width; }
    int bottom() const { return position.y + size.height; }
    bool operator==(const Rect&) const = default;
};

struct Guide
{
    bool vertical;
    double coordinate;
};

enum class Side { Top, Right, Bottom, Left };

struct Connection
{
    std::size_t display;
    std::size_t parent;
    Side side;
    int offset;
};

struct Drop
{
    Point position;
    Guide edge;
    std::optional<Guide> alignment;
};

// Matches the display client's layout: rotate the selected mode, translate
// from scale in 120ths, and round up to a whole logical pixel.
Size logicalSize(int width, int height, unsigned scale120, unsigned rotation);
bool overlaps(const Rect& a, const Rect& b);

// Find an edge near the pointer's proposed position. Every output can be a
// neighbour; a drop must leave a connected, non-overlapping desktop.
std::optional<Drop> snap(std::span<const Rect> monitors, std::size_t moving, Point proposed, double viewScale);

// Serialize the exact layout as a primary-rooted placement tree. Row order
// is irrelevant: a monitor can be attached to a neighbour listed after it.
std::optional<std::vector<Connection>> placementTree(std::span<const Rect> monitors, std::size_t primary);

} // namespace settings::displaygeometry
