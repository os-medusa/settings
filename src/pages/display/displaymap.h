// SPDX-License-Identifier: BSD-3-Clause

#pragma once

#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "displaygeometry.h"
#include "ui/view.h"

namespace cutefish::display {
class OutputModel;
}

namespace cutefish::ui {
class Label;
}

namespace settings {

class DisplayMap : public cutefish::ui::View
{
public:
    DisplayMap();
    bool refresh(const cutefish::display::OutputModel& model, int selected);
    std::function<void(int)> onSelected;
    std::function<void(const std::string&, displaygeometry::Point)> onMoved;

    cutefish::ui::SizeF sizeHint() const override { return {0, 300}; }
    bool acceptsPointer() const override { return true; }
    bool acceptsFocus() const override { return m_tiles.size() > 1; }

protected:
    void layout() override;
    void paint(cutefish::ui::Painter&) override;
    void pointerPress(const cutefish::ui::PointerEvent&) override;
    void pointerMove(const cutefish::ui::PointerEvent&) override;
    void pointerRelease(const cutefish::ui::PointerEvent&) override;
    bool keyPress(const cutefish::ui::KeyEvent&) override;
    void focusIn(cutefish::ui::FocusReason) override;
    void focusOut() override;
    void enabledChanged() override;

private:
    struct Tile
    {
        std::string id;
        std::vector<int> rows;
        displaygeometry::Rect box;
        std::string number;
        std::string name;
        bool primary;
        bool operator==(const Tile&) const = default;
    };

    struct Labels
    {
        cutefish::ui::Label* number;
        cutefish::ui::Label* name;
    };

    struct Drag
    {
        std::size_t tile;
        cutefish::ui::PointF start;
        cutefish::ui::PointF idleOrigin;
        double idleScale;
        displaygeometry::Point target;
        bool zoomed = false;
        bool moved = false;
        std::optional<displaygeometry::Drop> drop;
    };

    void zoomAtGrip(std::size_t tile, cutefish::ui::PointF grip);
    void cancelDrag();
    bool selected(const Tile&) const;
    cutefish::ui::RectF project(displaygeometry::Rect) const;
    displaygeometry::Rect shown(std::size_t index) const;

    std::vector<Tile> m_tiles;
    std::vector<displaygeometry::Rect> m_boxes;
    std::vector<Labels> m_labels;
    int m_selected = -1;
    std::optional<Drag> m_drag;
    cutefish::ui::PointF m_origin;
    double m_scale = 1;
};

} // namespace settings
