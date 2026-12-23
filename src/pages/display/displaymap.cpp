// SPDX-License-Identifier: BSD-3-Clause

#include "displaymap.h"

#include <algorithm>
#include <cmath>
#include <limits>

#include "base/i18n.h"
#include "cutefish/display/output_model.h"
#include "ui/keys.h"
#include "ui/label.h"
#include "ui/painter.h"
#include "ui/theme.h"
#include "ui/window.h"

using namespace cutefish::ui;
using cutefish::display::OutputModel;
using cutefish::i18n::tr;

namespace settings {
namespace geo = displaygeometry;

DisplayMap::DisplayMap()
{
    setName("display:map");
    setLayoutHints({.fillWidth = true});
    setClipsChildren(true);
    setCursorShape(CursorShape::Grab);
    setTouchBehavior(TouchBehavior::Drag);
}

bool DisplayMap::refresh(const OutputModel& model, int selectedRow)
{
    const auto requests = model.requests();
    const auto groups = model.mirrorGroups();
    std::vector<Tile> tiles;
    for (int row = 0; row < model.count(); ++row) {
        if (!model.isEnabled(row) || model.replicationSourceIndex(row) > 0)
            continue;
        const std::string id = model.id(row);
        const auto request = std::find_if(requests.begin(), requests.end(),
                                          [&](const auto& candidate) { return candidate.id == id; });
        if (request == requests.end())
            continue;
        const geo::Size size = geo::logicalSize(request->mode.width, request->mode.height, request->scale120,
                                                request->rotation);
        if (!size.width || !size.height)
            continue;
        const auto position = model.position(row);
        const auto name = model.name(row);
        Tile tile{id, {row}, {{position.x, position.y}, size}, std::to_string(row + 1),
                  name.empty() ? tr("Screen") : name, model.isPrimary(row)};
        // A mirror group occupies one logical rectangle; show its physical
        // numbers together and highlight it from any of their tabs.
        for (const auto& group : groups) {
            if (group.empty() || group.front() != id)
                continue;
            for (int other = 0; other < model.count(); ++other) {
                if (other != row && std::find(group.begin() + 1, group.end(), model.id(other)) != group.end()) {
                    tile.rows.push_back(other);
                    tile.number += " + " + std::to_string(other + 1);
                    const auto mirrorName = model.name(other);
                    tile.name += " / " + (mirrorName.empty() ? tr("Screen") : mirrorName);
                }
            }
        }
        tiles.push_back(std::move(tile));
    }
    if (tiles != m_tiles) {
        cancelDrag(); // Geometry or topology changed; never drop on a stale row.
        m_tiles = std::move(tiles);
        m_boxes.clear();
        for (std::size_t i = 0; i < m_tiles.size(); ++i) {
            const auto& tile = m_tiles[i];
            m_boxes.push_back(tile.box);
            if (i == m_labels.size()) {
                auto* number = addChild<Label>();
                number->setWeight(700);
                number->setTextAlignment(Label::TextAlignment::Center);
                auto* name = addChild<Label>();
                name->setTextAlignment(Label::TextAlignment::Center);
                name->setElide(Label::Elide::Middle);
                m_labels.push_back({number, name});
            }
            auto& labels = m_labels[i];
            labels.number->setText(tile.number);
            labels.number->setName("display:monitor:" + std::to_string(tile.rows.front() + 1));
            labels.name->setText(tile.name);
        }
        for (std::size_t i = m_tiles.size(); i < m_labels.size(); ++i) {
            m_labels[i].number->setVisible(false);
            m_labels[i].name->setVisible(false);
        }
        requestLayout();
        requestPaint();
    }
    if (m_selected != selectedRow) {
        m_selected = selectedRow;
        requestPaint();
    }
    // Hide the card for one physical display. A single mirror group is
    // visible, but does not offer dragging until there is another group.
    return m_tiles.size() > 1 || (!m_tiles.empty() && m_tiles.front().rows.size() > 1);
}

bool DisplayMap::selected(const Tile& tile) const
{
    return std::find(tile.rows.begin(), tile.rows.end(), m_selected) != tile.rows.end();
}

RectF DisplayMap::project(geo::Rect box) const
{
    return {m_origin.x + box.position.x * m_scale, m_origin.y + box.position.y * m_scale,
            box.size.width * m_scale, box.size.height * m_scale};
}

geo::Rect DisplayMap::shown(std::size_t index) const
{
    auto box = m_tiles[index].box;
    if (m_drag && m_drag->tile == index && m_drag->moved)
        box.position = m_drag->target;
    return box;
}

void DisplayMap::layout()
{
    if (m_tiles.empty())
        return;
    // Keep the coordinate transform still until release. Leave room around
    // the layout to move a monitor to the opposite side of a neighbour.
    if (!m_drag) {
        double left = m_tiles.front().box.position.x, top = m_tiles.front().box.position.y;
        double right = m_tiles.front().box.right(), bottom = m_tiles.front().box.bottom();
        double widest = 0, tallest = 0;
        for (const auto& tile : m_tiles) {
            left = std::min(left, double(tile.box.position.x));
            top = std::min(top, double(tile.box.position.y));
            right = std::max(right, double(tile.box.right()));
            bottom = std::max(bottom, double(tile.box.bottom()));
            widest = std::max(widest, double(tile.box.size.width));
            tallest = std::max(tallest, double(tile.box.size.height));
        }
        const auto area = localRect();
        const double room = m_tiles.size() > 1 ? 2.0 : 0.4;
        m_scale = std::max(0.000001, std::min((area.width - 12) / (right - left + widest * room),
                                             (area.height - 12) / (bottom - top + tallest * room)));
        m_origin = {(area.width - (left + right) * m_scale) / 2,
                    (area.height - (top + bottom) * m_scale) / 2};
    }
    for (std::size_t i = 0; i < m_tiles.size(); ++i) {
        const RectF box = project(shown(i));
        auto* number = m_labels[i].number;
        auto* name = m_labels[i].name;
        number->setFontSize(Theme::current().fontSize() + 3);
        const auto numberSize = number->sizeHint();
        const auto nameSize = name->sizeHint();
        const bool showNumber = box.width >= numberSize.width + 8 && box.height >= numberSize.height + 8;
        const bool showName = showNumber && box.width >= 44 && box.height >= numberSize.height + nameSize.height + 12;
        const double height = numberSize.height + (showName ? nameSize.height : 0);
        const double y = std::round(box.y + (box.height - height) / 2);
        number->setVisible(showNumber);
        name->setVisible(showName);
        if (showNumber)
            number->setGeometry({box.x + 4, y, box.width - 8, numberSize.height});
        if (showName)
            name->setGeometry({box.x + 5, y + numberSize.height, box.width - 10, nameSize.height});
    }
}

void DisplayMap::paint(Painter& painter)
{
    const auto& theme = Theme::current();
    painter.save();
    painter.clip(localRect());
    if (hasFocus())
        painter.drawRoundedRect(localRect(), {8}, theme.text.withAlpha(0.0), 1, theme.highlight);
    const auto paintTile = [&](std::size_t index) {
        const auto& tile = m_tiles[index];
        const bool moving = m_drag && m_drag->tile == index && m_drag->moved;
        const auto old = project(tile.box).shrunk(Margins::all(1));
        if (moving)
            painter.drawRoundedRect(old, {6}, theme.text.withAlpha(0.035), 1, theme.text.withAlpha(0.20));
        const auto box = project(shown(index)).shrunk(Margins::all(1));
        if (box.width < 3 || box.height < 3)
            return;
        const bool active = selected(tile) || moving;
        const bool valid = !moving || m_drag->drop.has_value();
        const auto accent = valid ? theme.highlight : theme.disabledText;
        painter.drawRoundedRect(box, {6}, active ? accent.withAlpha(0.18) : theme.text.withAlpha(0.075),
                                active ? 2 : 1, active ? accent : theme.text.withAlpha(0.24));
        if (tile.primary && box.width > 18 && box.height > 14)
            painter.fillRoundedRect({box.x + 5, box.y + 5, box.width - 10, 3}, 1.5,
                                    active ? accent : theme.text.withAlpha(0.65));
    };
    for (std::size_t i = 0; i < m_tiles.size(); ++i) {
        if (!m_drag || i != m_drag->tile)
            paintTile(i);
    }
    if (m_drag) {
        paintTile(m_drag->tile);
        if (m_drag->drop) {
            const auto paintGuide = [&](geo::Guide guide) {
                if (guide.vertical)
                    painter.drawVerticalLine(m_origin.x + guide.coordinate * m_scale, 4, localRect().height - 8,
                                             theme.highlight.withAlpha(0.8));
                else
                    painter.drawHorizontalLine(4, m_origin.y + guide.coordinate * m_scale, localRect().width - 8,
                                               theme.highlight.withAlpha(0.8));
            };
            paintGuide(m_drag->drop->edge);
            if (m_drag->drop->alignment)
                paintGuide(*m_drag->drop->alignment);
        }
    }
    painter.restore();
}

// Enlarge the *whole* map around the point being held, not just the moving
// tile. Its grip stays under the pointer, and labels, guides, hit testing
// and the logical-coordinate conversion continue to use one projection.
void DisplayMap::zoomAtGrip(std::size_t index, PointF grip)
{
    const RectF tile = project(m_tiles[index].box);
    const double grabX = grip.x - tile.x, grabY = grip.y - tile.y;
    double left = tile.x, right = tile.right(), top = tile.y, bottom = tile.bottom();
    for (std::size_t i = 0; i < m_tiles.size(); ++i) {
        if (i == index)
            continue;
        const RectF other = project(m_tiles[i].box);
        // Every point at which the held tile can touch this neighbour must
        // remain reachable with this particular grip, even near a corner.
        left = std::min(left, other.x - tile.width + grabX);
        right = std::max(right, other.right() + grabX);
        top = std::min(top, other.y - tile.height + grabY);
        bottom = std::max(bottom, other.bottom() + grabY);
    }
    const RectF area = localRect();
    double zoom = 1.35;
    const auto limit = [&zoom](double available, double extent) {
        if (extent > 0)
            zoom = std::min(zoom, (available - 4.0) / extent);
    };
    limit(grip.x, grip.x - left);
    limit(area.width - grip.x, right - grip.x);
    limit(grip.y, grip.y - top);
    limit(area.height - grip.y, bottom - grip.y);
    zoom = std::max(1.0, zoom);
    m_origin = {grip.x + (m_origin.x - grip.x) * zoom, grip.y + (m_origin.y - grip.y) * zoom};
    m_scale *= zoom;
}

void DisplayMap::pointerPress(const PointerEvent& event)
{
    if (event.button != MouseButton::Left)
        return;
    for (std::size_t i = m_tiles.size(); i > 0; --i) {
        const auto& tile = m_tiles[i - 1];
        if (!project(tile.box).contains(event.position))
            continue;
        const auto id = tile.id;
        const int row = selected(tile) ? m_selected : tile.rows.front();
        setFocus(FocusReason::Mouse);
        if (onSelected)
            onSelected(row);
        if (isEnabled() && m_tiles.size() > 1 && i <= m_tiles.size() && m_tiles[i - 1].id == id) {
            m_drag = Drag{i - 1, event.position, m_origin, m_scale, m_tiles[i - 1].box.position};
            setCursorShape(CursorShape::Grabbing);
        }
        return;
    }
}

void DisplayMap::pointerMove(const PointerEvent& event)
{
    if (!m_drag)
        return;
    auto& drag = *m_drag;
    const double dx = event.position.x - drag.start.x;
    const double dy = event.position.y - drag.start.y;
    drag.moved = std::hypot(dx, dy) >= 5;
    drag.drop.reset();
    auto position = m_boxes[drag.tile].position;
    if (drag.moved && localRect().contains(event.position)) {
        if (!drag.zoomed) {
            zoomAtGrip(drag.tile, drag.start);
            drag.zoomed = true;
        }
        constexpr int coordinateLimit = 32768;
        const auto moved = [&](int start, double delta) {
            return int(std::lround(std::clamp(start + delta / m_scale, -double(coordinateLimit),
                                             double(coordinateLimit))));
        };
        position = {moved(position.x, dx), moved(position.y, dy)};
        drag.drop = geo::snap(m_boxes, drag.tile, position, m_scale);
    } else {
        drag.moved = false;
    }
    drag.target = drag.drop ? drag.drop->position : position;
    requestLayout();
    requestPaint();
}

void DisplayMap::pointerRelease(const PointerEvent& event)
{
    if (!m_drag || event.button != MouseButton::Left)
        return;
    pointerMove(event);
    const auto drag = *m_drag;
    const auto tile = m_tiles[drag.tile];
    cancelDrag();
    if (drag.drop && drag.target != tile.box.position && onMoved
        && (event.device != PointerDevice::TouchScreen || (window() && window()->pointerInside())))
        onMoved(tile.id, drag.target);
}

void DisplayMap::cancelDrag()
{
    if (!m_drag)
        return;
    m_origin = m_drag->idleOrigin;
    m_scale = m_drag->idleScale;
    m_drag.reset();
    setCursorShape(CursorShape::Grab);
    requestLayout();
    requestPaint();
}

bool DisplayMap::keyPress(const KeyEvent& event)
{
    if (m_drag) {
        if (event.key != key::Escape)
            return false;
        cancelDrag();
        return true;
    }
    const int horizontal = int(event.key == key::Right) - int(event.key == key::Left);
    const int vertical = int(event.key == key::Down) - int(event.key == key::Up);
    if ((!horizontal && !vertical) || !onSelected || m_tiles.empty())
        return false;
    const auto current = std::find_if(m_tiles.begin(), m_tiles.end(), [this](const auto& tile) {
        return selected(tile);
    });
    if (current == m_tiles.end()) {
        onSelected(m_tiles.front().rows.front());
        return true;
    }
    const auto centre = [](const Tile& tile) {
        const auto& box = tile.box;
        return PointF{box.position.x + box.size.width / 2.0, box.position.y + box.size.height / 2.0};
    };
    const PointF start = centre(*current);
    int row = -1;
    double best = std::numeric_limits<double>::infinity();
    for (const auto& tile : m_tiles) {
        const PointF point = centre(tile);
        const double dx = point.x - start.x;
        const double dy = point.y - start.y;
        const double forward = horizontal * dx + vertical * dy;
        const double across = horizontal * dy + vertical * dx;
        // Prefer a tile across the edge rather than far off to one side.
        const double score = forward + 2 * std::abs(across);
        if (forward > 0 && score < best) {
            best = score;
            row = tile.rows.front();
        }
    }
    if (row < 0)
        return false;
    onSelected(row);
    return true;
}

void DisplayMap::focusIn(FocusReason) { requestPaint(); }

void DisplayMap::focusOut()
{
    cancelDrag();
    requestPaint();
}

void DisplayMap::enabledChanged()
{
    if (!isEnabled())
        cancelDrag();
}

} // namespace settings
