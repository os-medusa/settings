// SPDX-License-Identifier: BSD-3-Clause

#include "displaygeometry.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <vector>

namespace settings::displaygeometry {
namespace {

constexpr int minimumSharedEdge = 32;
constexpr double edgeTolerance = 16; // Map pixels, independent of monitor scale.
constexpr double alignTolerance = 9;

int sharedExtent(int startA, int endA, int startB, int endB)
{
    return std::min(endA, endB) - std::max(startA, startB);
}

std::optional<Side> sharedSide(const Rect& child, const Rect& parent)
{
    if (sharedExtent(child.position.y, child.bottom(), parent.position.y, parent.bottom())
        >= std::min({minimumSharedEdge, child.size.height, parent.size.height})) {
        if (child.position.x == parent.right())
            return Side::Right;
        if (child.right() == parent.position.x)
            return Side::Left;
    }
    if (sharedExtent(child.position.x, child.right(), parent.position.x, parent.right())
        >= std::min({minimumSharedEdge, child.size.width, parent.size.width})) {
        if (child.position.y == parent.bottom())
            return Side::Bottom;
        if (child.bottom() == parent.position.y)
            return Side::Top;
    }
    return std::nullopt;
}

template<typename Bounds, typename Connect>
bool traverse(std::size_t count, std::size_t root, Bounds at, Connect connect)
{
    std::vector<bool> visited(count);
    std::vector<std::size_t> queue{root};
    visited[root] = true;
    for (std::size_t i = 0; i < queue.size(); ++i) {
        for (std::size_t child = 0; child < count; ++child) {
            if (visited[child])
                continue;
            if (const auto side = sharedSide(at(child), at(queue[i]))) {
                visited[child] = true;
                queue.push_back(child);
                connect(child, queue[i], *side);
            }
        }
    }
    return queue.size() == count;
}

bool usable(std::span<const Rect> monitors, std::size_t moving, Point position)
{
    const Rect moved{position, monitors[moving].size};
    const auto at = [&](std::size_t i) -> const Rect& { return i == moving ? moved : monitors[i]; };
    for (std::size_t i = 0; i < monitors.size(); ++i) {
        if (i != moving && overlaps(moved, at(i)))
            return false;
    }
    // Moving a middle monitor must not leave the rest marooned on one side.
    return traverse(monitors.size(), moving, at, [](std::size_t, std::size_t, Side) {});
}

} // namespace

Size logicalSize(int width, int height, unsigned scale120, unsigned rotation)
{
    if (width <= 0 || height <= 0 || !scale120)
        return {};
    if (rotation % 2)
        std::swap(width, height);
    const auto scaled = [scale120](int pixels) {
        return int(std::min<long long>((120LL * pixels + scale120 - 1) / scale120,
                                      std::numeric_limits<int>::max()));
    };
    return {scaled(width), scaled(height)};
}

bool overlaps(const Rect& a, const Rect& b)
{
    return sharedExtent(a.position.x, a.right(), b.position.x, b.right()) > 0
           && sharedExtent(a.position.y, a.bottom(), b.position.y, b.bottom()) > 0;
}

std::optional<Drop> snap(std::span<const Rect> monitors, std::size_t moving, Point proposed, double viewScale)
{
    if (monitors.size() < 2 || moving >= monitors.size() || !std::isfinite(viewScale) || viewScale <= 0)
        return std::nullopt;
    const Size size = monitors[moving].size;
    std::optional<Drop> best;
    double bestScore = std::numeric_limits<double>::infinity();
    for (std::size_t i = 0; i < monitors.size(); ++i) {
        if (i == moving)
            continue;
        const Rect& other = monitors[i];
        // Orient the calculation so normal is across the shared edge, and
        // along is the axis on which starts, centres and ends can align.
        for (bool vertical : {false, true}) {
            const int normal = vertical ? proposed.x : proposed.y;
            const int along = vertical ? proposed.y : proposed.x;
            const int length = vertical ? size.height : size.width;
            const int depth = vertical ? size.width : size.height;
            const int start = vertical ? other.position.y : other.position.x;
            const int extent = vertical ? other.size.height : other.size.width;
            const int minimum = std::min({minimumSharedEdge, length, extent});
            const int low = start - length + minimum;
            const int high = start + extent - minimum;
            const int nearEdge = vertical ? other.position.x : other.position.y;
            const int farEdge = vertical ? other.right() : other.bottom();

            for (bool before : {false, true}) {
                const int edge = before ? nearEdge : farEdge;
                const int target = before ? edge - depth : edge;
                const double normalDistance = std::abs(double(normal) - target) * viewScale;
                if (normalDistance > edgeTolerance)
                    continue;

                const auto consider = [&](int offset, std::optional<Guide> alignment) {
                    const double alongDistance = std::abs(double(along) - offset) * viewScale;
                    if (offset < low || offset > high || alongDistance > edgeTolerance)
                        return;
                    const double score = std::hypot(normalDistance, alongDistance)
                                         - (alignment ? alignTolerance : 0);
                    const Point point = vertical ? Point{target, offset} : Point{offset, target};
                    if (score < bestScore && usable(monitors, moving, point)) {
                        bestScore = score;
                        best = Drop{point, {vertical, double(edge)}, alignment};
                    }
                };
                consider(std::clamp(along, low, high), std::nullopt);
                for (double part : {0.0, 0.5, 1.0}) {
                    const double line = start + extent * part;
                    const int aligned = int(std::lround(line - length * part));
                    if (std::abs(double(along) - aligned) * viewScale <= alignTolerance)
                        consider(aligned, Guide{!vertical, line});
                }
            }
        }
    }
    return best;
}

std::optional<std::vector<Connection>> placementTree(std::span<const Rect> monitors, std::size_t primary)
{
    if (primary >= monitors.size())
        return std::nullopt;
    for (std::size_t i = 0; i < monitors.size(); ++i) {
        if (monitors[i].size.width <= 0 || monitors[i].size.height <= 0)
            return std::nullopt;
        for (std::size_t j = 0; j < i; ++j) {
            if (overlaps(monitors[i], monitors[j]))
                return std::nullopt;
        }
    }
    std::vector<Connection> tree;
    const auto at = [&](std::size_t i) -> const Rect& { return monitors[i]; };
    const auto connect = [&](std::size_t child, std::size_t parent, Side side) {
        const auto a = at(child).position;
        const auto b = at(parent).position;
        const int offset = side == Side::Left || side == Side::Right ? a.y - b.y : a.x - b.x;
        tree.push_back({child, parent, side, offset});
    };
    if (!traverse(monitors.size(), primary, at, connect))
        return std::nullopt;
    return tree;
}

} // namespace settings::displaygeometry
