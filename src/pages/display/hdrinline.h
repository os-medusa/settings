// SPDX-License-Identifier: BSD-3-Clause
#pragma once

#include <functional>
#include <memory>
#include <optional>
#include <span>
#include "base/timer.h"
#include "hdrsampletarget.h"
#include "ui/geometry.h"

namespace cutefish::ui { class Window; }

namespace settings {

class HdrComparisonFrames;

// Shared pure geometric and payload constraints for the native inline adapter.
// Rectangles are window-relative logical coordinates.
bool comparisonRectInside(const cutefish::ui::RectF& image, const cutefish::ui::RectF& clip);
bool safeGoldenBayHdr(std::span<const uint32_t> words);

// Coordinates the Settings view and the additive native Toolkit plane API.
// The old Toolkit builds normally but never substitutes an SDR HDR image.
class InlineHdrComparison
{
public:
    InlineHdrComparison(HdrComparisonFrames&, std::function<void()> requestFresh,
                        std::function<void()> readyChanged);
    ~InlineHdrComparison();
    static bool supportedByToolkit();
    void authorize(std::optional<HdrSampleTarget> target);
    void geometryChanged(bool force = false);
    void hide();
    bool readyFor(const HdrSampleTarget&) const;
private:
    struct Backend;
    struct Placement {
        cutefish::ui::Window* window;
        cutefish::ui::RectF sdr, hdr;
        double scale;
        bool operator==(const Placement&) const = default;
    };
    std::optional<Placement> placement() const;
    void withdraw();
    void present(const Placement&, const HdrSampleTarget&);
    void statusChanged();

    HdrComparisonFrames& m_frames;
    std::function<void()> m_requestFresh, m_readyChanged;
    std::unique_ptr<Backend> m_backend;
    std::optional<Placement> m_observed;
    std::optional<HdrSampleTarget> m_latestTarget, m_presentedTarget;
    std::optional<Placement> m_presentedPlacement;
    cutefish::base::Timer m_settle;
    bool m_candidate = false, m_nativeEligible = false;
};
} // namespace settings
