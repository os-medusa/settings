// SPDX-License-Identifier: BSD-3-Clause
#include <gtest/gtest.h>
#include "pages/display/hdrsampletarget.h"

using namespace cutefish::display;
using namespace settings;

namespace {
struct Fixture {
    DisplayClient::State state;
    OutputColorSnapshot snapshot;
    Fixture()
    {
        state.instanceId = "instance";
        state.topologyGeneration = 2;
        state.appliedRevision = 7;
        PhysicalDisplay physical;
        physical.sessionId = "device-session-id";
        physical.connectorName = "DP-1";
        state.physical.push_back(physical);
        LogicalDisplay logical;
        logical.waylandName = "native-output-name";
        logical.destinations = {physical.sessionId};
        state.logical.push_back(logical);
        auto& c = snapshot.color;
        c.id = physical.sessionId;
        c.instance = state.instanceId;
        c.generation = state.topologyGeneration;
        c.revision = state.appliedRevision;
        c.active = c.requested = c.supported = true;
        c.scanoutBits = 10;
        c.effectiveWhite = 203;
        c.peak = 880;
        snapshot.presentation = OutputPresentationState{true, CrtcPresentationState::Enabled,
                                                         OutputPresentationRoute::HdrPq};
    }
    auto target() const { return hdrSampleTarget(state, snapshot); }
};
}

TEST(HdrSampleTarget, RequiresConfirmedHdrAndUniqueIndependentLogicalRoute)
{
    Fixture f;
    ASSERT_TRUE(f.target());
    EXPECT_EQ(f.target()->waylandName, "native-output-name");
    EXPECT_EQ(f.target()->output, "device-session-id");
    EXPECT_EQ(f.target()->white, 203);
    EXPECT_EQ(f.target()->peak, 880);
    f.snapshot.presentation.reset(); // Legacy boolean cannot authorize.
    EXPECT_FALSE(f.target());
    f = {};
    f.snapshot.presentation->configuredHdrTransport = std::nullopt;
    EXPECT_FALSE(f.target());
    f = {};
    f.snapshot.presentation->route = OutputPresentationRoute::Blanked;
    EXPECT_FALSE(f.target());
    f = {};
    f.snapshot.color.scanoutBits = 8;
    EXPECT_FALSE(f.target());
    f = {};
    f.snapshot.color.peak = f.snapshot.color.effectiveWhite;
    EXPECT_FALSE(f.target());
    f = {};
    f.state.logical.front().destinations.push_back("mirror");
    EXPECT_FALSE(f.target());
    f = {};
    f.state.logical.push_back(f.state.logical.front());
    EXPECT_FALSE(f.target());
    f = {};
    f.state.logical.front().waylandName.clear();
    EXPECT_FALSE(f.target());
    f = {};
    f.state.logical.front().waylandName = "DP-1\n";
    EXPECT_FALSE(f.target());
    f = {};
    f.snapshot.color.effectiveWhite = 80;
    f.snapshot.color.peak = 95;
    EXPECT_FALSE(f.target());
}

TEST(HdrSampleTarget, RejectsStaleOrUnconfirmedOutput)
{
    Fixture f;
    f.state.instanceId = "new instance";
    EXPECT_FALSE(f.target());
    f = {};
    ++f.state.topologyGeneration;
    EXPECT_FALSE(f.target());
    f = {};
    ++f.state.appliedRevision;
    EXPECT_FALSE(f.target());
    f = {};
    f.state.previewToken = "not-yet-kept";
    EXPECT_FALSE(f.target());
    f = {};
    f.snapshot.color.active = false;
    EXPECT_FALSE(f.target());
    f = {};
    f.state.physical.clear();
    EXPECT_FALSE(f.target());
    f = {};
    f.snapshot.softwareLuminance = SoftwareLuminanceState{true, 850, 850, 850, ""};
    auto stable = f.target();
    ASSERT_TRUE(stable);
    EXPECT_EQ(stable->dimGain, 850);
    f.snapshot.softwareLuminance = SoftwareLuminanceState{true, 700, 700, 700, ""};
    ASSERT_TRUE(f.target());
    EXPECT_NE(*stable, *f.target()); // Gain-only change invalidates the sample.
    f.snapshot.softwareLuminance->effectivePermille.reset();
    EXPECT_FALSE(f.target());
    f.snapshot.softwareLuminance = SoftwareLuminanceState{true, 700, 700, 850, ""};
    EXPECT_FALSE(f.target()); // Not a confirmed value yet.
}

TEST(HdrSampleProtocol, RequiresFreshStateThenColorBeforeAcceptingShown)
{
    using E = HdrSampleProtocol::Event;
    HdrSampleProtocol protocol;
    EXPECT_FALSE(protocol.authorize());
    EXPECT_FALSE(protocol.stateVerified());
    EXPECT_EQ(protocol.receive("REA"), E::None);
    EXPECT_EQ(protocol.receive("DY 1\n"), E::Ready);
    EXPECT_FALSE(protocol.authorize());
    EXPECT_TRUE(protocol.stateVerified());
    EXPECT_FALSE(protocol.stateVerified());
    EXPECT_TRUE(protocol.authorize());
    EXPECT_FALSE(protocol.authorize());
    EXPECT_EQ(protocol.receive("SHOWN 1\n"), E::Shown);
    EXPECT_EQ(protocol.receive("SHOWN 1\n"), E::Invalid);
}

TEST(HdrSampleProtocol, RejectsWrongVersionPrematureOrUnsolicitedOutput)
{
    using E = HdrSampleProtocol::Event;
    HdrSampleProtocol protocol;
    EXPECT_EQ(protocol.receive("SHOWN 1\n"), E::Invalid);
    protocol = {};
    EXPECT_EQ(protocol.receive("READY 2\n"), E::Invalid);
    protocol = {};
    EXPECT_EQ(protocol.receive("READY 1\nSHOWN 1\n"), E::Invalid);
    protocol = {};
    EXPECT_EQ(protocol.receive("READY 1\n"), E::Ready);
    EXPECT_EQ(protocol.receive("SH"), E::Invalid);
}


TEST(HdrSampleTarget, InlineWhitePreviewAuthorizesOnlyAcknowledgedOwnedAndPresentedIntent)
{
    Fixture f;
    const auto before = f.target();
    ASSERT_TRUE(before);
    InlineWhitePreview white{*before, 310};
    EXPECT_FALSE(white.bind(f.state, true)); // In-flight, no token yet.
    f.state.previewToken = "our-white-token";
    ++f.state.appliedRevision;
    EXPECT_FALSE(white.bind(f.state, false));
    EXPECT_FALSE(white.presented(f.state, f.snapshot, false));
    EXPECT_TRUE(white.bind(f.state, true));
    EXPECT_FALSE(white.presented(f.state, f.snapshot, true)); // Stale color reply.
    f.snapshot.color.revision = f.state.appliedRevision;
    f.snapshot.color.white = 310;
    f.snapshot.color.effectiveWhite = 310;
    ASSERT_TRUE(white.presented(f.state, f.snapshot, true));
    EXPECT_FALSE(f.target()); // Fullscreen never accepts a preview token.
    EXPECT_FALSE(white.presented(f.state, f.snapshot, false)); // Ownership gone.
    f.snapshot.color.white = 311;
    EXPECT_FALSE(white.presented(f.state, f.snapshot, true)); // Not the requested white.
    f.snapshot.color.white = 310;
    f.snapshot.presentation->route = OutputPresentationRoute::Blanked;
    EXPECT_FALSE(white.presented(f.state, f.snapshot, true));
    f.snapshot.presentation->route = OutputPresentationRoute::HdrPq;
    f.snapshot.color.peak += 1;
    EXPECT_FALSE(white.presented(f.state, f.snapshot, true)); // Other output property changed.
    f.snapshot.color.peak -= 1;
    ++f.state.appliedRevision;
    ++f.snapshot.color.revision;
    EXPECT_FALSE(white.bind(f.state, true)); // A later unrelated revision is never adopted.
    EXPECT_FALSE(white.presented(f.state, f.snapshot, true));
    --f.state.appliedRevision;
    --f.snapshot.color.revision;
    f.state.previewToken = "different-token";
    EXPECT_FALSE(white.bind(f.state, true));
    EXPECT_FALSE(white.presented(f.state, f.snapshot, true));
    f.state.previewToken = "our-white-token";
    white.finishing = true;
    EXPECT_FALSE(white.presented(f.state, f.snapshot, true));
}
