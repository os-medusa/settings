// SPDX-License-Identifier: BSD-3-Clause
// Executes native widgets and keyboard input. Only the compositor reply and
// the outbound IPC boundary are injected. This is not an actual HDR link.
#include <gtest/gtest.h>
#include <cstdlib>
#include "pagetest.h"
#include "pages/display/colorpanel.h"
#include "ui/keys.h"
#include "ui/label.h"
#include "ui/test_input.h"
#include "ui/text_field.h"
#include "widgets/standardbutton.h"

using namespace cutefish::ui;
using settings::testing::findView;
namespace {
class TestPanel : public settings::OutputColorPanel {
public:
    using OutputColorPanel::complete;
    using OutputColorPanel::present;
    int attempts = 0, white = 0;
    bool hdr = false;
    std::string output;
    void submitPreview(
        const settings::outputcolor::State &state, bool requestedHdr, int requestedWhite) override
    {
        ++attempts;
        output = state.id;
        hdr = requestedHdr;
        white = requestedWhite;
    }
};
}
TEST(DisplayColorPanel, KeyboardValidatesPreviewsAndResetsThePresentedPhysicalOutput)
{
    Window window;
    auto owned = std::make_unique<TestPanel>();
    auto *panel = owned.get();
    window.setContentView(std::move(owned));
    window.resize({ 720, 640 });
    window.show();
    settings::outputcolor::State state;
    state.id = "DP-test";
    state.supported = true;
    state.requested = true;
    state.active = true;
    state.white = 260;
    state.effectiveWhite = 260;
    state.peak = 880;
    state.scanoutBits = 10;
    state.status = "active";
    state.encoding = "BT.2020 RGB / ST 2084 (PQ)";
    panel->present(state);
    auto image = window.grab(1000000000);
    ASSERT_FALSE(image.isNull());
    // Optional device-free capture for release QA. Never populated with hardware measurements.
    if (const char *png = std::getenv("MEDUSA_HDR_TEST_PANEL_PNG"))
        ASSERT_TRUE(image.savePng(png));
    auto *status = findView<Label>(panel, "display:hdr-status");
    auto *field = findView<TextField>(panel, "display:hdr-white");
    auto *reason = findView<Label>(panel, "display:hdr-reason");
    auto *button = findView<settings::StandardButton>(panel, "display:hdr-preview-white");
    auto *reset = findView<settings::StandardButton>(panel, "display:hdr-reset");
    ASSERT_TRUE(status && reason && field && button && reset);
    EXPECT_TRUE(panel->isVisible());
    EXPECT_EQ(field->text(), "260");
    EXPECT_EQ(status->text(), "HDR is active.");
    TestInput::setKeyboardFocus(window, true);
    field->setText("401");
    button->setFocus();
    TestInput::typeKey(window, key::Return);
    EXPECT_EQ(panel->attempts, 0);
    EXPECT_TRUE(reason->isVisible());
    field->setText("320");
    button->setFocus();
    TestInput::typeKey(window, key::Return);
    EXPECT_EQ(panel->attempts, 1);
    EXPECT_EQ(panel->white, 320);
    EXPECT_TRUE(panel->hdr);
    EXPECT_EQ(panel->output, "DP-test");
    EXPECT_FALSE(button->isEnabled());
    panel->complete(true, "");
    reset->setFocus();
    TestInput::typeKey(window, key::Space);
    EXPECT_EQ(panel->attempts, 2);
    EXPECT_FALSE(panel->hdr);
    EXPECT_EQ(panel->white, 203);
    panel->complete(true, "");
    state.active = false;
    state.supported = false;
    state.requested = false;
    state.status = "unsupported";
    panel->present(state);
    EXPECT_FALSE(button->isEnabled());
    EXPECT_EQ(status->text(), "HDR is not available on this output.");
    panel->present({});
    EXPECT_FALSE(panel->isVisible());
}
