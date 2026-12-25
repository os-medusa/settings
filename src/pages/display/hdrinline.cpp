// SPDX-License-Identifier: BSD-3-Clause
#include "hdrinline.h"
#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <fstream>
#include <vector>
#include "hdrcomparison.h"
#include "ui/window.h"
#include "widgets/picture.h"
#include "window/page.h"
#include "window/settingswindow.h"
#ifdef SETTINGS_HAVE_TOOLKIT_COLOR_COMPARISON
#include "ui/color_comparison.h"
#endif

using namespace std::chrono_literals;
using namespace cutefish::ui;
namespace settings {
namespace {
constexpr int assetWidth = 768, assetHeight = 320;
constexpr size_t assetWords = size_t(assetWidth) * assetHeight;

RectF boundsInWindow(const View& view)
{
    const PointF start = view.mapToWindow({0, 0});
    const PointF end = view.mapToWindow({view.geometry().width, view.geometry().height});
    return {start.x, start.y, end.x - start.x, end.y - start.y};
}

#ifdef SETTINGS_HAVE_TOOLKIT_COLOR_COMPARISON
std::vector<uint32_t> asset(const char* name)
{
    if constexpr (std::endian::native != std::endian::little)
        return {};
    std::ifstream stream(dataPath(std::string("images/hdr/") + name), std::ios::binary);
    std::vector<uint32_t> words(assetWords);
    if (!stream.read(reinterpret_cast<char*>(words.data()), words.size() * sizeof(uint32_t))
        || stream.peek() != std::char_traits<char>::eof())
        return {};
    return words;
}
#endif
}

bool comparisonRectInside(const RectF& image, const RectF& clip)
{
    return std::isfinite(image.x) && std::isfinite(image.y)
        && std::isfinite(image.width) && std::isfinite(image.height)
        && image.width > 0 && image.height > 0 && image.x >= clip.x && image.y >= clip.y
        && image.right() <= clip.right() && image.bottom() <= clip.bottom();
}

bool safeGoldenBayHdr(std::span<const uint32_t> words)
{
    if (words.size() != assetWords)
        return false;
    size_t bright = 0, veryBright = 0;
    for (const uint32_t word : words) {
        if ((word >> 30) != 3)
            return false;
        const uint32_t highest = std::max({(word >> 20) & 1023, (word >> 10) & 1023, word & 1023});
        // Rounded-down source limits in 10-bit ST2084 code values: 600 nits
        // ≈712, 400 nits ≈668, 203 nits ≈594. Bound high channel coverage,
        // not just average RGB. This is a source constraint, not a panel
        // luminance claim; the package assets are independently hash-tested.
        if (highest > 712)
            return false;
        bright += highest > 594;
        veryBright += highest > 668;
    }
    return bright <= words.size() * 12 / 100 && veryBright <= words.size() * 4 / 100;
}

struct InlineHdrComparison::Backend
{
#ifdef SETTINGS_HAVE_TOOLKIT_COLOR_COMPARISON
    explicit Backend(Window* window) : native(window) {}
    ColorComparison native;
#endif
};

InlineHdrComparison::InlineHdrComparison(HdrComparisonFrames& frames, std::function<void()> requestFresh,
                                         std::function<void()> readyChanged)
    : m_frames(frames), m_requestFresh(std::move(requestFresh)), m_readyChanged(std::move(readyChanged))
{
    m_settle.setSingleShot(true);
    m_settle.setInterval(120ms);
    m_settle.onTimeout = [this] {
        if (m_candidate && placement())
            m_requestFresh();
    };
}
InlineHdrComparison::~InlineHdrComparison()
{
    m_settle.stop();
    // Native surfaces withdrawn before the window or the frames go away.
    m_backend.reset();
}
bool InlineHdrComparison::supportedByToolkit()
{
#ifdef SETTINGS_HAVE_TOOLKIT_COLOR_COMPARISON
    return true;
#else
    return false;
#endif
}

std::optional<InlineHdrComparison::Placement> InlineHdrComparison::placement() const
{
    auto* window = m_frames.window();
    if (!supportedByToolkit() || !window || !window->isActive() || !window->hasKeyboardFocus())
        return {};
    const auto sdr = boundsInWindow(*m_frames.sdrFrame()), hdr = boundsInWindow(*m_frames.hdrFrame());
    const auto size = window->size();
    const RectF root{0, 0, size.width, size.height};
    if (!comparisonRectInside(sdr, root) || !comparisonRectInside(hdr, root)
        || sdr.right() > hdr.x || std::abs(sdr.width - hdr.width) > 1e-6
        || std::abs(sdr.height - hdr.height) > 1e-6)
        return {};
    // Never allow a native above-parent plane to cross a clipped/hidden page,
    // a transformed/translucent ancestor, or the floating settings header.
    for (const View* view = &m_frames; view; view = view->parent()) {
        if (!view->isVisible() || !view->isEnabled() || view->opacity() != 1
            || view->transform().scale != 1)
            return {};
        auto clip = boundsInWindow(*view);
        if (dynamic_cast<const Page*>(view)) {
            clip.y += SettingsWindow::headerHeight;
            clip.height -= SettingsWindow::headerHeight;
        } else if (!view->clipsChildren())
            continue;
        if (!comparisonRectInside(sdr, clip) || !comparisonRectInside(hdr, clip))
            return {};
    }
    return Placement{window, sdr, hdr, window->scale()};
}

bool InlineHdrComparison::readyFor(const HdrSampleTarget& target) const
{
#ifdef SETTINGS_HAVE_TOOLKIT_COLOR_COMPARISON
    const auto current = placement();
    return m_backend && m_presentedTarget == target && current
        && m_presentedPlacement == current
        && m_backend->native.canTarget(target.waylandName, current->sdr, current->hdr)
        && m_backend->native.status() == ColorComparison::Status::Ready;
#else
    (void)target;
    return false;
#endif
}

void InlineHdrComparison::withdraw()
{
#ifdef SETTINGS_HAVE_TOOLKIT_COLOR_COMPARISON
    if (m_backend)
        m_backend->native.hide();
#endif
    m_presentedTarget.reset();
    m_presentedPlacement.reset();
    m_frames.sdrFrame()->setNativePresented(false);
    m_frames.hdrFrame()->setNativePresented(false);
    if (m_readyChanged)
        m_readyChanged();
}

void InlineHdrComparison::hide()
{
    m_candidate = false;
    m_latestTarget.reset();
    m_settle.stop();
    withdraw();
}

void InlineHdrComparison::geometryChanged(bool force)
{
    if (!supportedByToolkit())
        return;
    const auto current = placement();
    if (!force && current == m_observed)
        return;
    m_observed = current;
    // Native subsurfaces are not clipped by Skia's scrolling layer. Withdraw
    // synchronously on any move before revalidating after the layout settles.
    withdraw();
    m_settle.stop();
    if (m_candidate && current)
        m_settle.start();
}

void InlineHdrComparison::authorize(std::optional<HdrSampleTarget> target)
{
    m_candidate = supportedByToolkit() && target.has_value();
    m_latestTarget = target;
    if (!m_candidate) {
        hide();
        return;
    }
    const auto current = placement();
    m_observed = current;
    if (!current || m_settle.isActive()) {
        withdraw();
        return;
    }
    present(*current, *target);
}

void InlineHdrComparison::present(const Placement& place, const HdrSampleTarget& target)
{
#ifdef SETTINGS_HAVE_TOOLKIT_COLOR_COMPARISON
    if (!m_backend) {
        auto sdr = asset("golden-bay-sdr-xrgb8888.raw");
        auto hdr = asset("golden-bay-hdr-xr30.raw");
        if (sdr.size() != assetWords || !std::ranges::all_of(sdr, [](uint32_t w) { return w >> 24 == 255; })
            || !safeGoldenBayHdr(hdr))
            return;
        m_backend = std::make_unique<Backend>(place.window);
        if (!m_backend->native.setImages(assetWidth, assetHeight, sdr, hdr)) {
            m_backend.reset();
            return;
        }
        m_backend->native.onChanged = [this] { statusChanged(); };
    }
    m_nativeEligible = m_backend->native.canTarget(target.waylandName, place.sdr, place.hdr);
    if (!m_nativeEligible) {
        withdraw();
        return;
    }
    if (m_presentedTarget == target && m_presentedPlacement == place)
        return;
    withdraw();
    m_presentedTarget = target;
    m_presentedPlacement = place;
    m_backend->native.setTarget(target.waylandName, place.sdr, place.hdr);
    statusChanged();
#else
    (void)place;
    (void)target;
#endif
}
void InlineHdrComparison::statusChanged()
{
#ifdef SETTINGS_HAVE_TOOLKIT_COLOR_COMPARISON
    if (!m_backend)
        return;
    const auto current = placement();
    const bool eligible = m_candidate && m_latestTarget && current
            && m_backend->native.canTarget(m_latestTarget->waylandName, current->sdr, current->hdr);
    const bool restored = eligible && !m_nativeEligible;
    m_nativeEligible = eligible;
    const bool ready = eligible && m_presentedTarget && m_presentedPlacement == current
            && m_backend->native.status() == ColorComparison::Status::Ready;
    // READY is real native source submission, not a hardware measurement.
    // Until then the right view remains an honest placeholder.
    m_frames.sdrFrame()->setNativePresented(ready);
    m_frames.hdrFrame()->setNativePresented(ready);
    if (m_readyChanged)
        m_readyChanged();
    if (!eligible || (m_presentedPlacement && m_presentedPlacement != current)) {
        if (m_presentedTarget)
            withdraw();
        if (current != m_observed)
            geometryChanged();
    } else if (restored && !m_settle.isActive()) {
        // A focus/output/logind recovery needs fresh service evidence. Do
        // not retry merely because a protocol error reported Unavailable.
        m_presentedTarget.reset();
        m_presentedPlacement.reset();
        m_requestFresh();
    }
#endif
}
} // namespace settings
