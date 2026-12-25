// SPDX-License-Identifier: BSD-3-Clause
// Executes native widgets and keyboard input. Only the compositor reply and
// the outbound IPC boundary are injected. This is not an actual HDR link.
#include <gtest/gtest.h>
#include <cstdlib>
#include <fstream>
#include <limits>
#include <unistd.h>
#include "pagetest.h"
#include "pages/display/colorpanel.h"
#include "pages/display/hdrinline.h"
#include "widgets/picture.h"
#include "ui/keys.h"
#include "ui/dialog_window.h"
#include "ui/label.h"
#include "ui/test_input.h"
#include "ui/test_driver.h"
#include "ui/row_combo_box.h"
#include "ui/text_field.h"
#include "ui/slider.h"
#include "widgets/sliderrow.h"
#include "widgets/standardbutton.h"
#include "widgets/listrow.h"

using namespace cutefish::ui;
using settings::testing::findView;
namespace {
class TestPanel : public settings::OutputColorPanel {
public:
    using OutputColorPanel::OutputColorPanel;
    using OutputColorPanel::complete;
    using OutputColorPanel::present;
    using OutputColorPanel::presentSnapshot;
    using OutputColorPanel::previewIccFile;
    int imports = 0, clears = 0, dimAttempts = 0, gainPermille = 1000;
    int attempts = 0, white = 0;
    bool hdr = false;
    std::string output;
    void submitIccPreview(const cutefish::display::OutputColorState &state,
                          const cutefish::base::dbus::UnixFd &fd) override
    {
        ++imports;
        output = state.id;
        char byte = 0;
        EXPECT_EQ(pread(fd.fd(), &byte, 1, 0), 1);
        EXPECT_EQ(byte, 'Z');
    }
    void submitClearIcc(const cutefish::display::OutputColorState &state) override
    {
        ++clears;
        output = state.id;
    }
    void submitDimPreview(const cutefish::display::OutputColorSnapshot &state, int value) override
    {
        ++dimAttempts;
        output = state.color.id;
        gainPermille = value;
    }
    void submitPreview(
        const cutefish::display::OutputColorState &state, bool requestedHdr, int requestedWhite) override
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
    auto owned = std::make_unique<TestPanel>(nullptr, nullptr, settings::OutputColorPanel::Mode::HdrPage);
    auto *panel = owned.get();
    window.setContentView(std::move(owned));
    window.resize({ 720, 640 });
    window.show();
    cutefish::display::OutputColorState state;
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
    auto *button = findView<DialogButton>(panel, "display:hdr-preview-white");
    auto *reset = findView<DialogButton>(panel, "display:hdr-reset");
    ASSERT_TRUE(status && reason && field && button && reset);
    EXPECT_TRUE(panel->isVisible());
    EXPECT_EQ(field->text(), "260");
    EXPECT_EQ(status->text(), "HDR is active.");
    TestInput::setKeyboardFocus(window, true);
    auto* disclosure = findView<settings::ListRow>(panel, "display:color-toggle-details");
    auto* details = findView(panel, "display:color-details");
    ASSERT_TRUE(disclosure && details);
    EXPECT_FALSE(details->isVisible()); // Calibration is now outside diagnostics.
    EXPECT_TRUE(field->isVisible());
    field->setText("401");
    button->setFocus();
    TestInput::typeKey(window, key::Return);
    EXPECT_EQ(panel->attempts, 0);
    EXPECT_TRUE(reason->parent()->isVisible());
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
    disclosure->setFocus();
    TestInput::typeKey(window, key::Space);
    EXPECT_TRUE(details->isVisible());
    EXPECT_EQ(status->text(), "HDR is not available on this output.");
    panel->present({});
    EXPECT_FALSE(findView(panel, "display:hdr-controls")->isVisible());
    EXPECT_TRUE(findView(panel, "display:hdr-empty")->isVisible());
}

TEST(DisplayColorPanel, HidesNewDiagnosticsAndControlsWithoutSupportingState)
{
    TestPanel panel;
    cutefish::display::OutputColorState s;
    s.id = "eDP-test";
    auto *headroom = findView<settings::InfoRow>(&panel, "display:hdr-headroom");
    auto *icc = findView<settings::InfoRow>(&panel, "display:sdr-icc");
    auto *hdr = findView<settings::SwitchRow>(&panel, "display:hdr-switch");
    ASSERT_TRUE(headroom && icc && hdr);

    panel.present(s);
    EXPECT_FALSE(headroom->isVisible()); // Older or SDR-only compositor.
    EXPECT_FALSE(icc->isVisible());
    EXPECT_FALSE(hdr->isVisible());
    s.sdrIcc = cutefish::display::SdrIccState{false, true, "Preview", true, true};
    panel.present(s);
    EXPECT_TRUE(icc->isVisible()); // A first ICC preview is active but not yet saved.
    s.sdrIcc.reset();

    s.active = s.requested = s.supported = true;
    s.targetHeadroom = 4.5;
    panel.present(s);
    EXPECT_TRUE(headroom->isVisible());
    EXPECT_TRUE(hdr->isVisible());

    s.active = false;
    s.sdrIcc = cutefish::display::SdrIccState{true, false, "profile rejected"};
    panel.present(s);
    EXPECT_FALSE(headroom->isVisible());
    EXPECT_TRUE(icc->isVisible()); // Diagnostic only, not a switch or picker.
    s.sdrIcc.reset();
    panel.present(s);
    EXPECT_FALSE(icc->isVisible());
}

TEST(DisplayColorPanel, IccChooserRequiresCapabilityAndFileBelongsToOriginalSelection)
{
    Window window;
    auto owned = std::make_unique<TestPanel>();
    auto& panel = *owned;
    window.setContentView(std::move(owned));
    window.resize({520, 500});
    window.show();
    TestDriver driver(window, [](const std::string& message) { ADD_FAILURE() << message; });
    auto *choose = findView<RowComboBox>(&panel, "display:icc-profile");
    ASSERT_TRUE(choose);
    cutefish::display::OutputColorState s;
    s.id = "A"; s.instance = "instance"; s.generation = 2; s.revision = 5;
    panel.present(s);
    EXPECT_FALSE(choose->isVisible());
    s.iccSelectable = true;
    s.sdrIcc = cutefish::display::SdrIccState{false,false,"Not configured"};
    panel.present(s);
    EXPECT_TRUE(choose->isVisible());
    char pattern[] = "/tmp/cutefish-settings-icc-XXXXXX";
    auto fd = cutefish::base::dbus::UnixFd::adopt(mkstemp(pattern));
    ASSERT_TRUE(fd.isValid());
    struct Cleanup { const char* p; ~Cleanup(){ unlink(p); } } cleanup{pattern};
    ASSERT_EQ(write(fd.fd(),"Z",1),1);
    ASSERT_EQ(ftruncate(fd.fd(),132),0);
    const auto expected = s;
    s.id = "B";
    panel.present(s);
    panel.previewIccFile(expected,pattern);
    EXPECT_EQ(panel.imports,0); // Never applies to B after selecting on A.
    s.id = "A";
    ++s.revision;
    panel.present(s);
    panel.previewIccFile(expected,pattern);
    EXPECT_EQ(panel.imports,0);
    panel.previewIccFile(s,"/non-existent/icc-profile");
    EXPECT_EQ(panel.imports,0);
    panel.previewIccFile(s,pattern);
    EXPECT_EQ(panel.imports,1);
    EXPECT_EQ(panel.output,"A");
    EXPECT_FALSE(choose->isEnabled());
    panel.complete(true,"");
    s.sdrIcc = cutefish::display::SdrIccState{true,true,"Active"};
    panel.present(s);
    ASSERT_TRUE(choose->isVisible());
    driver.layout();
    ASSERT_TRUE(driver.click("display:icc-profile"));
    ASSERT_TRUE(driver.choosePopupItem("Default (no profile)"));
    EXPECT_EQ(panel.clears,1);
    EXPECT_EQ(panel.output,"A");
    EXPECT_FALSE(choose->isEnabled());
    panel.complete(true, "");

    // A pop-up opened on A cannot send its action to B after a topology change.
    driver.layout();
    ASSERT_TRUE(driver.click("display:icc-profile"));
    s.id = "B";
    panel.present(s);
    ASSERT_TRUE(driver.choosePopupItem("Default (no profile)"));
    EXPECT_EQ(panel.clears,1);
    s.sdrIcc = cutefish::display::SdrIccState{false,false,"Not configured"};
    panel.present(s);
    driver.layout();
    ASSERT_TRUE(driver.click("display:icc-profile"));
    ASSERT_TRUE(driver.choosePopupItem("Default (no profile)"));
    EXPECT_EQ(panel.clears,1); // Default is a no-op when no profile is assigned.
    EXPECT_EQ(choose->currentText(), "Default (no profile)");

}

TEST(DisplayColorPanel, DarkOrUnconfirmedPresentationDoesNotClaimSdrOrOfferTransportChange)
{
    using namespace cutefish::display;
    TestPanel panel;
    auto* status = findView<Label>(&panel, "display:hdr-status");
    auto* configured = findView<settings::InfoRow>(&panel, "display:configured-transport");
    auto* hdr = findView<settings::SwitchRow>(&panel, "display:hdr-switch");
    auto* reset = findView<DialogButton>(&panel, "display:hdr-reset");
    auto* choose = findView<RowComboBox>(&panel, "display:icc-profile");
    ASSERT_TRUE(status && configured && hdr && reset && choose);
    OutputColorSnapshot snapshot;
    snapshot.color.id = "A"; snapshot.color.supported = true; snapshot.color.requested = true;
    snapshot.color.iccSelectable = true;
    snapshot.color.sdrIcc = SdrIccState{true,false,"Configured"};
    snapshot.presentation = OutputPresentationState{true,CrtcPresentationState::Disabled,OutputPresentationRoute::None};
    panel.presentSnapshot(snapshot);
    EXPECT_EQ(status->text(),"HDR requested; no active display presentation.");
    EXPECT_TRUE(configured->isVisible());
    EXPECT_FALSE(hdr->isEnabled());
    EXPECT_FALSE(reset->isEnabled());
    EXPECT_FALSE(choose->isVisible());
    reset->onClicked(); // Even an injected action cannot send a dark-route preview.
    EXPECT_EQ(panel.attempts,0);

    snapshot.presentation->route = OutputPresentationRoute::Unknown;
    snapshot.presentation->crtc = CrtcPresentationState::Unknown;
    panel.presentSnapshot(snapshot);
    EXPECT_EQ(status->text(),"HDR requested; display presentation is unconfirmed.");
    EXPECT_FALSE(hdr->isEnabled());
    snapshot.presentation->route = OutputPresentationRoute::Blanked;
    snapshot.presentation->crtc = CrtcPresentationState::Enabled;
    panel.presentSnapshot(snapshot);
    EXPECT_EQ(status->text(),"HDR requested; the display is blanked.");
    EXPECT_FALSE(reset->isEnabled());

    snapshot.presentation->route = OutputPresentationRoute::Sdr;
    panel.presentSnapshot(snapshot);
    EXPECT_EQ(status->text(),"HDR requested; SDR output is active.");
    EXPECT_TRUE(hdr->isEnabled());
    EXPECT_TRUE(choose->isVisible());
    // Original protocol without additive fields still works.
    panel.present(snapshot.color);
    EXPECT_FALSE(configured->isVisible());
    EXPECT_TRUE(hdr->isEnabled());
}

TEST(DisplayColorPanel, SoftwareDimIsAnExplicitSelectedOutputDraftNotAContinuousWrite)
{
    using namespace cutefish::display;
    TestPanel panel;
    auto* slider = findView<settings::SliderRow>(&panel,"display:dim-slider");
    auto* preview = findView<settings::StandardButton>(&panel,"display:dim-preview");
    auto* effective = findView<settings::InfoRow>(&panel,"display:dim-effective");
    auto* saved = findView<settings::InfoRow>(&panel,"display:dim-saved");
    ASSERT_TRUE(slider && preview && effective && saved);
    OutputColorSnapshot s;
    s.color.id = "A"; s.color.instance = "instance"; s.color.generation = 1; s.color.revision = 1;
    panel.presentSnapshot(s);
    EXPECT_FALSE(slider->isVisible());
    EXPECT_FALSE(preview->isVisible());
    s.presentation = OutputPresentationState{false,CrtcPresentationState::Enabled,OutputPresentationRoute::Sdr};
    s.softwareLuminance = SoftwareLuminanceState{true,1000,1000,1000,""};
    panel.presentSnapshot(s);
    EXPECT_TRUE(slider->isVisible());
    EXPECT_TRUE(effective->isVisible());
    EXPECT_TRUE(saved->isVisible());
    EXPECT_FALSE(preview->isEnabled());
    EXPECT_FALSE(preview->isVisible()); // The action appears only for a changed local draft.
    ASSERT_TRUE(slider->onMoved);
    slider->onMoved(700);
    slider->onMoved(640);
    EXPECT_TRUE(preview->isVisible());
    slider->onMoved(1000);
    EXPECT_FALSE(preview->isVisible());
    slider->onMoved(640);
    EXPECT_EQ(panel.dimAttempts,0); // Moving never sends a preview.
    EXPECT_TRUE(preview->isEnabled());
    preview->onClicked();
    EXPECT_EQ(panel.dimAttempts,1);
    EXPECT_EQ(panel.output,"A");
    EXPECT_EQ(panel.gainPermille,640);
    EXPECT_FALSE(preview->isEnabled());
    panel.complete(false,"Rejected");
    auto* feedback = findView<settings::Footnote>(&panel, "display:dim-feedback");
    ASSERT_TRUE(feedback);
    EXPECT_TRUE(feedback->isVisible());
    EXPECT_EQ(feedback->label()->text(), "Rejected");
    panel.complete(true,"");
    EXPECT_FALSE(feedback->isVisible());

    s.color.id = "B";
    panel.presentSnapshot(s);
    EXPECT_EQ(slider->slider()->value(),1000);
    EXPECT_FALSE(preview->isEnabled());
    preview->onClicked();
    EXPECT_EQ(panel.dimAttempts,1);
    slider->onMoved(800);
    ++s.color.revision; // An external output operation invalidates the draft.
    panel.presentSnapshot(s);
    EXPECT_EQ(slider->slider()->value(),1000);
    EXPECT_FALSE(preview->isEnabled());
    preview->onClicked();
    EXPECT_EQ(panel.dimAttempts,1);

    s.softwareLuminance->effectivePermille.reset();
    panel.presentSnapshot(s);
    EXPECT_FALSE(slider->isVisible());
    EXPECT_FALSE(preview->isVisible());
    s.softwareLuminance->effectivePermille = 1000;
    s.presentation->crtc = CrtcPresentationState::Disabled;
    s.presentation->route = OutputPresentationRoute::None;
    panel.presentSnapshot(s);
    EXPECT_FALSE(slider->isVisible());
    preview->onClicked();
    EXPECT_EQ(panel.dimAttempts,1);
}

TEST(DisplayColorPanel, GroupsControlsByScopeAndCollapsesDetailsAtNarrowWidths)
{
    using namespace cutefish::display;
    Window window;
    auto owned = std::make_unique<TestPanel>();
    auto* panel = owned.get();
    window.setContentView(std::move(owned));
    window.resize({380, 720});
    window.show();

    auto* color = findView(panel, "display:color-section");
    const auto* comfort = findView(panel, "display:comfort-section");
    auto* details = findView(panel, "display:color-details");
    auto* disclosure = findView<settings::ListRow>(panel, "display:color-toggle-details");
    auto* dim = findView(panel, "display:dim-group");
    ASSERT_TRUE(color && comfort && details && disclosure && dim);
    EXPECT_FALSE(color->isVisible());
    EXPECT_FALSE(comfort->isVisible());
    panel->setNightLightAvailable(true);
    EXPECT_TRUE(panel->isVisible());
    EXPECT_TRUE(comfort->isVisible());
    EXPECT_FALSE(color->isVisible());
    EXPECT_FALSE(dim->isVisible());

    OutputColorSnapshot snap;
    snap.color.id = "DP-QA";
    snap.color.supported = snap.color.iccSelectable = true;
    snap.color.encoding = "sRGB";
    snap.presentation = OutputPresentationState{false, CrtcPresentationState::Enabled,
                                                OutputPresentationRoute::Sdr};
    snap.softwareLuminance = SoftwareLuminanceState{true, 850, 850, 850, ""};
    panel->presentSnapshot(snap);
    ASSERT_TRUE(color->isVisible());
    ASSERT_TRUE(dim->isVisible());
    EXPECT_FALSE(details->isVisible());
    auto* choose = findView(color, "display:icc-profile");
    ASSERT_TRUE(choose && choose->isVisible());
    EXPECT_TRUE(findView(dim, "display:dim-slider"));
    EXPECT_TRUE(findView(details, "display:configured-transport"));
    EXPECT_FALSE(findView(details, "display:dim-saved"));
    EXPECT_FALSE(findView(details, "display:hdr-white"));
    EXPECT_TRUE(findView(dim, "display:dim-saved"));
    EXPECT_TRUE(findView(color, "display:hdr-open"));
    panel->setOutputControlsEnabled(false);
    EXPECT_FALSE(choose->isEnabled());
    EXPECT_FALSE(dim->isEnabled());
    EXPECT_TRUE(panel->nightLightHost()->isEnabled());
    panel->setOutputControlsEnabled(true);

    auto image = window.grab(1000000000);
    ASSERT_FALSE(image.isNull());
    const auto toggleRect = settings::testing::windowRect(window, "display:hdr-open");
    const auto dimRect = settings::testing::windowRect(window, "display:dim-slider");
    EXPECT_GT(toggleRect.height, 0);
    EXPECT_GT(dimRect.y, toggleRect.y + toggleRect.height);
    EXPECT_LE(toggleRect.x + toggleRect.width, 381);
    if (const char* png = std::getenv("MEDUSA_DISPLAY_COMPACT_PNG"))
        ASSERT_TRUE(image.savePng(png));

    panel->presentSnapshot(std::nullopt);
    EXPECT_FALSE(color->isVisible());
    EXPECT_FALSE(dim->isVisible());
    EXPECT_TRUE(comfort->isVisible());
    panel->setNightLightAvailable(false);
    EXPECT_FALSE(panel->isVisible());
}


TEST(DisplayColorPanel, OverviewReportsConfirmedHdrAndDoesNotExposeHdrControls)
{
    using namespace cutefish::display;
    Window window;
    auto owned = std::make_unique<TestPanel>();
    auto* panel = owned.get();
    window.setContentView(std::move(owned));
    window.resize({500, 480});
    window.show();
    TestDriver driver(window, [](const std::string& message) { ADD_FAILURE() << message; });
    OutputColorSnapshot snap;
    snap.color.id = "selected"; snap.color.supported = true;
    snap.presentation = OutputPresentationState{false, CrtcPresentationState::Enabled,
                                                OutputPresentationRoute::Sdr};
    panel->presentSnapshot(snap);
    EXPECT_TRUE(driver.shows("display:hdr-open"));
    EXPECT_FALSE(driver.shows("display:hdr-switch"));
    EXPECT_TRUE(driver.showsText("HDR off"));
    int opens = 0;
    panel->onOpenHdr = [&] { ++opens; };
    ASSERT_TRUE(driver.click("display:hdr-open"));
    EXPECT_EQ(opens, 1);
    snap.color.requested = true;
    panel->presentSnapshot(snap);
    EXPECT_TRUE(driver.showsText("HDR requested"));
    snap.color.active = true;
    snap.presentation = OutputPresentationState{true, CrtcPresentationState::Enabled,
                                                OutputPresentationRoute::HdrPq};
    panel->presentSnapshot(snap);
    EXPECT_TRUE(driver.showsText("HDR active"));
    snap.color.active = snap.color.requested = snap.color.supported = false;
    snap.presentation = OutputPresentationState{false, CrtcPresentationState::Enabled,
                                                OutputPresentationRoute::Sdr};
    panel->presentSnapshot(snap);
    EXPECT_TRUE(driver.showsText("HDR unavailable"));
}


TEST(DisplayColorPanel, ComparisonFramesAreEqualAndWhiteDraftIsLocalUntilExplicitPreview)
{
    using namespace cutefish::display;
    Window window;
    auto owned = std::make_unique<TestPanel>(nullptr, nullptr, settings::OutputColorPanel::Mode::HdrPage);
    auto* panel = owned.get();
    window.setContentView(std::move(owned));
    window.resize({640, 620});
    window.show();
    TestDriver driver(window, [](const std::string& message) { ADD_FAILURE() << message; });
    OutputColorSnapshot s;
    s.color.id = "A";
    s.color.instance = "instance";
    s.color.generation = 1;
    s.color.revision = 1;
    s.color.active = s.color.requested = s.color.supported = true;
    s.color.white = 203;
    s.presentation = OutputPresentationState{true, CrtcPresentationState::Enabled,
                                              OutputPresentationRoute::HdrPq};
    panel->presentSnapshot(s);
    auto* field = findView<TextField>(panel, "display:hdr-white");
    auto* slider = findView<Slider>(panel, "display:hdr-white-slider");
    auto* preview = findView<DialogButton>(panel, "display:hdr-preview-white");
    auto* card = findView(panel, "display:hdr-comparison");
    ASSERT_TRUE(field && slider && preview && card);
    EXPECT_FALSE(driver.shows("display:hdr-status")); // No redundant active status.
    EXPECT_FALSE(preview->isEnabled());
    EXPECT_EQ(slider->value(), 203);
    for (auto width : {640, 380}) {
        window.resize({double(width), 620});
        driver.layout();
        auto image = window.grab(1000000000);
        ASSERT_FALSE(image.isNull());
        const auto a = settings::testing::windowRect(window, "display:hdr-sdr-image");
        const auto b = settings::testing::windowRect(window, "display:hdr-pq-image");
        ASSERT_GT(a.height, 0);
        ASSERT_GT(b.height, 0);
        EXPECT_NEAR(a.width, b.width, 1);
        EXPECT_NEAR(a.height, b.height, 1);
        EXPECT_NEAR(a.width / a.height, 2.4, .06);
        EXPECT_NEAR(b.width / b.height, 2.4, .06);
        EXPECT_GT(b.x, a.x + a.width);
    }

    driver.setKeyboardFocus(true);
    slider->setFocus();
    TestInput::typeKey(window, key::Right);
    EXPECT_EQ(field->text(), "204");
    EXPECT_EQ(panel->attempts, 0);
    EXPECT_TRUE(preview->isEnabled());
    panel->presentSnapshot(s); // Same revision should not erase a draft.
    EXPECT_EQ(field->text(), "204");
    field->setText("342");
    EXPECT_EQ(slider->value(), 342);
    EXPECT_EQ(panel->attempts, 0);
    preview->setFocus();
    TestInput::typeKey(window, key::Return);
    EXPECT_EQ(panel->attempts, 1);
    EXPECT_EQ(panel->white, 342);
    EXPECT_TRUE(panel->hdr);
    EXPECT_FALSE(preview->isEnabled());
    panel->complete(true, "");
    ++s.color.revision;
    s.color.white = 250;
    panel->presentSnapshot(s);
    EXPECT_EQ(slider->value(), 250);
    EXPECT_EQ(field->text(), "250");
    EXPECT_FALSE(preview->isEnabled());
    s.color.active = s.color.requested = false;
    s.presentation = OutputPresentationState{false, CrtcPresentationState::Enabled, OutputPresentationRoute::Sdr};
    panel->presentSnapshot(s);
    EXPECT_TRUE(driver.shows("display:hdr-status"));
    EXPECT_TRUE(driver.shows("display:hdr-pq-image"));
    EXPECT_TRUE(driver.showsText("Enable HDR to compare"));
    s.color.supported = false;
    panel->presentSnapshot(s);
    EXPECT_FALSE(driver.shows("display:hdr-comparison"));
}


TEST(DisplayColorPanel, InlineHdrRequiresUnclippedGeometryAndBoundedPackedAsset)
{
    using settings::comparisonRectInside;
    const RectF visible{100, 40, 400, 300};
    EXPECT_TRUE(comparisonRectInside({110, 50, 160, 160.0 / 2.4}, visible));
    EXPECT_FALSE(comparisonRectInside({110, 39, 160, 160.0 / 2.4}, visible));
    EXPECT_FALSE(comparisonRectInside({400, 50, 160, 160.0 / 2.4}, visible));
    EXPECT_FALSE(comparisonRectInside({110, 50, 0, 100}, visible));
    EXPECT_FALSE(comparisonRectInside({std::numeric_limits<double>::quiet_NaN(), 50, 1, 1}, visible));

    std::vector<uint32_t> words(768 * 320);
    std::ifstream stream(settings::dataPath("images/hdr/golden-bay-hdr-xr30.raw"), std::ios::binary);
    ASSERT_TRUE(stream.read(reinterpret_cast<char*>(words.data()), words.size() * sizeof(uint32_t)));
    ASSERT_EQ(stream.peek(), std::char_traits<char>::eof());
    EXPECT_TRUE(settings::safeGoldenBayHdr(words));
    auto original = words[0];
    words[0] = 0; // missing opaque X bits
    EXPECT_FALSE(settings::safeGoldenBayHdr(words));
    words[0] = 0xffffffffu; // excessive encoded source peak
    EXPECT_FALSE(settings::safeGoldenBayHdr(words));
    words[0] = original;
    EXPECT_TRUE(settings::safeGoldenBayHdr(words));
    EXPECT_FALSE(settings::safeGoldenBayHdr(std::span(words).first(words.size() - 1)));
    std::fill(words.begin(), words.end(), 0xc0000000u | 710u << 20 | 710u << 10 | 710u);
    EXPECT_FALSE(settings::safeGoldenBayHdr(words)); // No full-field bright image.
}
