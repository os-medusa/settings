// SPDX-License-Identifier: BSD-3-Clause
#pragma once

#include <algorithm>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include "cutefish/display/display_client.h"

namespace settings {

struct HdrSampleTarget
{
    std::string output, instance, waylandName;
    uint64_t generation = 0, revision = 0;
    int peak = 0, white = 0;
    std::optional<int> dimGain;
    bool operator==(const HdrSampleTarget&) const = default;
};

// Capability evidence comes from the live compositor snapshot, not from the
// display name, connector type, EDID alone, or a requested HDR switch. A
// protocol description of PQ alone is also insufficient to prove presentation.
inline std::optional<HdrSampleTarget> hdrSampleTarget(
    const cutefish::display::DisplayClient::State& state,
    const cutefish::display::OutputColorSnapshot& snap,
    std::string_view authorizedWhitePreviewToken = {})
{
    using namespace cutefish::display;
    const auto& s = snap.color;
    const auto& p = snap.presentation;
    if (state.instanceId.empty() || state.previewToken != authorizedWhitePreviewToken || s.id.empty()
        || s.instance != state.instanceId || s.generation != state.topologyGeneration
        || s.revision != state.appliedRevision || !s.active || !s.requested
        || !p || p->crtc != CrtcPresentationState::Enabled
        || p->route != OutputPresentationRoute::HdrPq
        || !p->configuredHdrTransport.value_or(false)
        || s.scanoutBits < 10 || s.effectiveWhite < 80 || s.effectiveWhite > 500
        || s.peak < 100 || s.peak <= s.effectiveWhite || s.peak > 10000)
        return {};
    // A present software-dimming report must itself be settled. Include its
    // effective value in the pinned identity, so a later gain change aborts
    // even when a compositor leaves the applied topology revision unchanged.
    std::optional<int> dimGain;
    if (const auto& dim = snap.softwareLuminance; dim) {
        if (!dim->effectivePermille || dim->requestedPermille != dim->confirmedPermille
            || *dim->effectivePermille != dim->confirmedPermille)
            return {};
        dimGain = dim->effectivePermille;
    }
    if (std::count_if(state.physical.begin(), state.physical.end(), [&](const auto& output) {
            return output.sessionId == s.id;
        }) != 1)
        return {};
    std::string name;
    for (const auto& logical : state.logical) {
        if (std::find(logical.destinations.begin(), logical.destinations.end(), s.id)
                == logical.destinations.end())
            continue;
        if (logical.destinations.size() != 1 || logical.waylandName.empty() || !name.empty())
            return {};
        name = logical.waylandName;
    }
    if (name.empty() || name.size() > 128 || name.find_first_of("\r\n") != std::string::npos
        || name.find('\0') != std::string::npos || std::count_if(state.logical.begin(), state.logical.end(), [&](const auto& logical) {
            return logical.waylandName == name;
        }) != 1)
        return {};
    return HdrSampleTarget{s.id, s.instance, std::move(name), s.generation, s.revision,
                           s.peak, s.effectiveWhite, dimGain};
}

// Only a white-only action made while a genuine inline pair was active can
// enter this flow. Bind exactly once when our DisplayClient owns the preview;
// the new color reply must prove the intended value and unchanged HDR route.
struct InlineWhitePreview
{
    HdrSampleTarget before;
    int white = 0;
    std::string token;
    uint64_t acknowledgedRevision = 0;
    bool finishing = false;

    bool contextMatches(const cutefish::display::DisplayClient::State& state) const
    {
        return state.instanceId == before.instance && state.topologyGeneration == before.generation;
    }
    bool bind(const cutefish::display::DisplayClient::State& state, bool owned)
    {
        if (!owned || state.previewToken.empty() || !contextMatches(state)
            || state.appliedRevision <= before.revision)
            return false;
        if (token.empty()) {
            token = state.previewToken;
            acknowledgedRevision = state.appliedRevision;
        }
        return token == state.previewToken && acknowledgedRevision == state.appliedRevision;
    }
    bool owns(const cutefish::display::DisplayClient::State& state, bool owned) const
    {
        return owned && !token.empty() && token == state.previewToken;
    }
    std::optional<HdrSampleTarget> presented(
        const cutefish::display::DisplayClient::State& state,
        const cutefish::display::OutputColorSnapshot& snap, bool owned) const
    {
        if (finishing || !owns(state, owned) || !contextMatches(state)
            || snap.color.id != before.output || snap.color.white != white
            || state.appliedRevision != acknowledgedRevision
            || state.appliedRevision <= before.revision)
            return {};
        auto target = hdrSampleTarget(state, snap, token);
        if (!target || target->waylandName != before.waylandName
            || target->peak != before.peak || target->dimGain != before.dimGain)
            return {};
        return target;
    }
};

// The viewer may display no PQ pixels on READY; it first needs a fresh
// compositor state and then a fresh color snapshot. Unsolicited, duplicated,
// malformed or premature protocol lines are an error, never an authorization.
class HdrSampleProtocol
{
public:
    enum class Stage { WaitingReady, VerifyState, VerifyColor, WaitingShown, Shown };
    enum class Event { None, Ready, Shown, Invalid };
    Stage stage() const { return m_stage; }
    Event receive(std::string_view bytes)
    {
        if (bytes.empty())
            return Event::None;
        if ((m_stage != Stage::WaitingReady && m_stage != Stage::WaitingShown)
            || bytes.size() > 64 || m_input.size() + bytes.size() > 64)
            return Event::Invalid;
        m_input += bytes;
        const std::string_view expected = m_stage == Stage::WaitingReady ? "READY 1\n" : "SHOWN 1\n";
        if (!expected.starts_with(m_input))
            return Event::Invalid;
        if (m_input.size() != expected.size())
            return Event::None;
        const auto line = std::exchange(m_input, {});
        if (m_stage == Stage::WaitingReady && line == "READY 1\n") {
            m_stage = Stage::VerifyState;
            return Event::Ready;
        }
        if (m_stage == Stage::WaitingShown && line == "SHOWN 1\n") {
            m_stage = Stage::Shown;
            return Event::Shown;
        }
        return Event::Invalid;
    }
    bool stateVerified()
    {
        if (m_stage != Stage::VerifyState)
            return false;
        m_stage = Stage::VerifyColor;
        return true;
    }
    bool authorize()
    {
        if (m_stage != Stage::VerifyColor)
            return false;
        m_stage = Stage::WaitingShown;
        return true;
    }
private:
    Stage m_stage = Stage::WaitingReady;
    std::string m_input;
};

} // namespace settings
