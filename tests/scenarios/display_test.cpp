// SPDX-FileCopyrightText: 2026 Reion Wong <reionwong@gmail.com>
// SPDX-License-Identifier: BSD-3-Clause

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <tuple>
#include <vector>

#include "base/dbus.h"
#include "base/event_loop.h"
#include "base/json.h"
#include "cutefish/display/display_types.h"
#include "scenario.h"
#include "ui/keys.h"
#include "ui/scroll_view.h"
#include "ui/segmented_control.h"
#include "ui/slider.h"
#include "ui/switch.h"
#include "ui/test_input.h"
#include "ui/text_field.h"
#include "widgets/listrow.h"
#include "widgets/rowcombobox.h"

using namespace cutefish;
using namespace cutefish::base;
using namespace cutefish::display;
using namespace cutefish::ui;
using namespace settings;
using namespace std::chrono_literals;

namespace {

// A DRM card node that exists, for the brightness row's connector name.
std::string cardDevice()
{
    std::error_code error;
    for (const auto& entry : std::filesystem::directory_iterator("/dev/dri", error)) {
        if (entry.path().filename().string().starts_with("card"))
            return entry.path().string();
    }
    return {};
}

using Request = std::tuple<std::string, bool, RequestedMode, uint32_t, uint32_t>;
struct HdrRequest {
    std::string instance;
    uint64_t generation, revision;
    std::string id;
    bool hdr;
    int32_t white;
};

// The compositor's display service, the night light and brightness of
// cutefish-services, on a thread of their own: the page reads brightness
// with blocking calls.
class FakeServices
{
public:
    enum class Layout { Single, Extended, Mirrored, Three };

    enum class ColorApi { Absent, BuiltInOnly, BothOutputs, BothOutputsHdrExternal, Unsupported };

    explicit FakeServices(Layout layout = Layout::Single, bool reject = false, ColorApi colorApi = ColorApi::Absent)
    {
        std::promise<void> ready;
        m_thread = std::thread([this, &ready, layout, reject, colorApi] { run(ready, layout, reject, colorApi); });
        ready.get_future().get();
    }

    ~FakeServices()
    {
        m_handle.post([this] { m_loop->quit(); });
        m_thread.join();
    }

    // False when another connection owns a name: the page would talk to that
    // service instead.
    bool owned() const { return m_owned; }
    void unplugLast() { m_handle.post([this] { m_unplug(); }); }
    void setNightAvailable(bool value) { m_handle.post([this, value] { m_setNightAvailable(value); }); }
    std::vector<std::vector<Request>> requests() const { return locked(m_requests); }
    std::vector<std::vector<Placement>> placements() const { return locked(m_placements); }
    std::vector<bool> previews() const { return locked(m_previews); }
    std::vector<HdrRequest> hdrRequests() const { return locked(m_hdrRequests); }
    std::vector<std::string> confirmed() const { return locked(m_confirmed); }
    std::vector<std::string> reverted() const { return locked(m_reverted); }
    int32_t schedule() const { return locked(m_schedule); }
    bool nightEnabled() const { return locked(m_nightEnabled); }
    std::vector<std::string> brightnessDisplays() const { return locked(m_brightnessDisplays); }

private:
    template<typename T>
    T locked(const T& value) const
    {
        std::lock_guard lock(m_mutex);
        return value;
    }

    void run(std::promise<void>& ready, Layout layout, bool reject, ColorApi colorApi)
    {
        EventLoop loop;
        m_loop = &loop;
        m_handle = loop.handle();
        std::unique_ptr<dbus::Connection> bus = dbus::Connection::open(dbus::Connection::Bus::Session, &loop);
        std::unique_ptr<dbus::Connection> services = dbus::Connection::open(dbus::Connection::Bus::Session, &loop);

        PhysicalDisplay panel;
        panel.sessionId = "eDP-1";
        panel.connectorName = "eDP-1";
        panel.devicePath = cardDevice();
        panel.connectionType = 1;
        panel.capabilities = ColorTransformCapability;
        panel.recommendedScale120 = 180;
        for (const auto& [width, height] : {std::pair{2160, 1440}, std::pair{1920, 1280}, std::pair{1080, 720}}) {
            Mode mode;
            mode.width = width;
            mode.height = height;
            mode.refreshMilliHz = 60000;
            mode.preferred = width == 2160;
            mode.current = width == 2160;
            panel.modes.push_back(mode);
        }
        std::vector<PhysicalDisplay> physical = {panel};
        LogicalDisplay logical;
        logical.id = "eDP-1";
        logical.destinations = {"eDP-1"};
        logical.width = 1440;
        logical.height = 960;
        logical.scale120 = 180;
        logical.primary = true;
        std::vector<LogicalDisplay> logicals = {logical};
        if (layout != Layout::Single) {
            auto external = panel;
            external.sessionId = external.connectorName = "DP-1";
            external.connectionType = 2;
            physical.push_back(external);
            if (layout == Layout::Mirrored) {
                logicals.front().destinations.push_back("DP-1");
            } else {
                logical.id = "DP-1";
                logical.destinations = {"DP-1"};
                logical.primary = false;
                logical.x = layout == Layout::Three ? -logical.width : logical.width;
                logicals.push_back(logical);
                if (layout == Layout::Three) {
                    external.sessionId = external.connectorName = "DP-2";
                    physical.push_back(external);
                    logical.id = "DP-2";
                    logical.destinations = {"DP-2"};
                    logical.x = logical.width;
                    logicals.push_back(logical);
                }
            }
        }
        uint64_t generation = 1;
        uint64_t revision = 1;
        std::vector<Placement> placements;
        std::vector<LogicalDisplay> savedLogicals;
        std::vector<Placement> savedPlacements;
        std::string previewToken;
        // Distinct saved whites make it observable which physical output an
        // HDR page is editing, even when both outputs are on an SDR route.
        std::map<std::string, std::pair<bool, int32_t>> colors;
        for (const auto& output : physical)
            colors.emplace(output.sessionId,
                           std::pair{colorApi == ColorApi::BothOutputsHdrExternal && output.sessionId == "DP-1",
                                     output.sessionId == "eDP-1" ? 203 : 310});
        auto savedColors = colors;

        dbus::Object display(bus.get(), "/org/cutefish/DisplayConfig1", "org.cutefish.DisplayConfig1");
        display.addMethod("GetState", [&] {
            const auto deadline = std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::system_clock::now().time_since_epoch() + 20s).count();
            return std::make_tuple(std::string("test"), std::string("seat0"), generation, revision, physical,
                                   logicals, placements, previewToken,
                                   previewToken.empty() ? uint64_t(0) : uint64_t(deadline));
        });
        // Older services have no color method at all. Both the builtin-only
        // and two-output configurations use actual, distinct color replies.
        // Unsupported HDR deliberately still has SDR ICC/dimming capabilities.
        if (colorApi != ColorApi::Absent) {
            display.addMethod("GetOutputColorState", [&] {
                using V = base::json::Value;
                V::Array rows;
                for (const auto& output : physical) {
                    if (colorApi == ColorApi::BuiltInOnly && output.sessionId != "eDP-1")
                        continue;
                    const auto [hdr, white] = colors.at(output.sessionId);
                    const bool supported = colorApi != ColorApi::Unsupported;
                    rows.push_back(V::object({{"id", output.sessionId}, {"supported", supported},
                        {"requested", hdr}, {"active", hdr}, {"referenceWhite", white},
                        {"status", hdr ? "active" : supported ? "off" : "unsupported"},
                        {"configuredHdrTransport", hdr}, {"crtcState", "enabled"},
                        {"presentationRoute", hdr ? "hdr-pq" : "sdr"}, {"iccSelectable", !hdr},
                        {"effectiveReferenceWhite", hdr ? V(white) : V()},
                        {"scanoutBitsPerChannel", hdr ? V(10) : V()},
                        {"sdrIcc", V::object({{"configured", false}, {"active", false}, {"status", ""}})},
                        {"softwareLuminance", V::object({{"selectable", true}, {"requestedPermille", 850},
                            {"effectivePermille", 850}, {"confirmedPermille", 850}, {"reason", ""}})}}));
                }
                return V::object({{"version", 1}, {"instance", "test"}, {"generation", std::to_string(generation)},
                    {"revision", std::to_string(revision)}, {"outputs", std::move(rows)}}).serialize();
            });
            display.addMethod("PreviewOutputColor", [&](const std::string& instance, uint64_t gen, uint64_t rev,
                                                        const std::string& id, bool hdr, int32_t white) {
                std::string token;
                {
                    std::lock_guard lock(m_mutex);
                    m_hdrRequests.push_back({instance, gen, rev, id, hdr, white});
                    token = "hdr-" + std::to_string(m_hdrRequests.size());
                }
                const bool present = std::any_of(physical.begin(), physical.end(), [&](const auto& output) {
                    return output.sessionId == id;
                });
                const bool valid = instance == "test" && gen == generation && rev == revision && present
                        && colorApi != ColorApi::Unsupported && white >= 80 && white <= 400
                        && (colorApi != ColorApi::BuiltInOnly || id == "eDP-1") && previewToken.empty();
                if (!valid) {
                    display.emitSignal("OperationFinished", token, false, false, uint32_t(ErrorCode::StaleConfiguration),
                                       std::string("Rejected test preview"), std::vector<std::string>{id},
                                       generation, revision);
                    return token;
                }
                savedColors = colors;
                savedLogicals = logicals;
                savedPlacements = placements;
                previewToken = token;
                colors.at(id) = {hdr, white};
                ++revision;
                display.emitSignal("OperationFinished", token, true, false, uint32_t(0), std::string(),
                                   std::vector<std::string>{id}, generation, revision);
                display.emitSignal("StateChanged", generation, revision);
                display.emitSignal("OutputColorChanged", id);
                return token;
            });
        }
        m_unplug = [&] {
            physical.pop_back();
            logicals.pop_back();
            display.emitSignal("StateChanged", ++generation, ++revision);
        };
        const auto configure = [&](bool preview) {
            return [&, preview](const std::string&, uint64_t, uint64_t, const std::vector<Request>& displays,
                                const std::string&, const std::vector<Placement>& requested, const MirrorGroups&) {
                std::string token;
                {
                    std::lock_guard lock(m_mutex);
                    m_requests.push_back(displays);
                    m_previews.push_back(preview);
                    m_placements.push_back(requested);
                    token = "token-" + std::to_string(m_requests.size());
                }
                if (reject) {
                    display.emitSignal("OperationFinished", token, false, false, uint32_t(ErrorCode::CommitFailed),
                                       std::string(), std::vector<std::string>(), generation, revision);
                    return token;
                }
                if (preview) {
                    previewToken = token;
                    savedLogicals = logicals;
                    savedPlacements = placements;
                    savedColors = colors;
                }
                ++revision;
                for (const auto& [id, enabled, mode, scale120, rotation] : displays) {
                    for (auto& screen : physical) {
                        if (screen.sessionId == id) {
                            for (Mode& candidate : screen.modes)
                                candidate.current = candidate.width == mode.width && candidate.height == mode.height;
                        }
                    }
                    for (auto& screen : logicals) {
                        if (screen.id == id) {
                            screen.scale120 = scale120;
                            screen.rotation = rotation;
                        }
                    }
                }
                placements = requested;
                for (const auto& place : placements) {
                    const auto child = std::find_if(logicals.begin(), logicals.end(),
                                                    [&](const auto& monitor) { return monitor.id == place.displayId; });
                    const auto parent = std::find_if(logicals.begin(), logicals.end(),
                                                     [&](const auto& monitor) { return monitor.id == place.parentId; });
                    if (child == logicals.end() || parent == logicals.end())
                        continue;
                    switch (place.edge) {
                    case 0:
                        child->x = parent->x + place.offset;
                        child->y = parent->y - child->height;
                        break;
                    case 1:
                        child->x = parent->x + parent->width;
                        child->y = parent->y + place.offset;
                        break;
                    case 2:
                        child->x = parent->x + place.offset;
                        child->y = parent->y + parent->height;
                        break;
                    case 3:
                        child->x = parent->x - child->width;
                        child->y = parent->y + place.offset;
                        break;
                    }
                }
                display.emitSignal("OperationFinished", token, true, false, uint32_t(0), std::string(),
                                   std::vector<std::string>(), generation, revision);
                display.emitSignal("StateChanged", generation, revision);
                return token;
            };
        };
        display.addMethod("SetConfiguration", configure(false));
        display.addMethod("ApplyConfiguration", configure(true));
        display.addMethod("ConfirmConfiguration", [&](const std::string& token) {
            {
                std::lock_guard lock(m_mutex);
                m_confirmed.push_back(token);
            }
            previewToken.clear();
            display.emitSignal("StateChanged", generation, revision);
        });
        display.addMethod("RevertConfiguration", [&](const std::string& token) {
            previewToken.clear();
            logicals = savedLogicals;
            placements = savedPlacements;
            colors = savedColors;
            {
                std::lock_guard lock(m_mutex);
                m_reverted.push_back(token);
            }
            display.emitSignal("StateChanged", generation, ++revision);
            display.emitSignal("OutputColorChanged", std::string());
        });
        display.addSignal("StateChanged", "tt");
        display.addSignal("OutputColorChanged", "s");
        display.addSignal("OperationFinished", "sbbusastt");
        display.addSignal("PreviewChanged", "sttt");
        display.publish();
        m_owned = bus->requestName("org.cutefish.DisplayConfig");

        bool nightAvailable = true;
        dbus::Object nightLight(services.get(), "/org/cutefish/Services/NightLight", "org.cutefish.Services.NightLight");
        nightLight.addProperty("enabled", [this] { return locked(m_nightEnabled); });
        nightLight.addProperty("temperature", [] { return 0.5; });
        nightLight.addProperty("schedule", [this] { return locked(m_schedule); });
        nightLight.addProperty("customStart", [] { return int32_t(18 * 60); });
        nightLight.addProperty("customEnd", [] { return int32_t(6 * 60); });
        nightLight.addProperty("available", [&] { return nightAvailable; });
        m_setNightAvailable = [&](bool value) {
            nightAvailable = value;
            nightLight.emitSignal("availableChanged", value);
        };
        nightLight.addProperty("sunset", [] { return int32_t(18 * 60 + 30); });
        nightLight.addProperty("sunrise", [] { return int32_t(6 * 60 + 15); });
        nightLight.addMethod("setEnabled", [&](bool value) {
            {
                std::lock_guard lock(m_mutex);
                m_nightEnabled = value;
            }
            nightLight.emitSignal("enabledChanged", value);
        });
        nightLight.addMethod("setSchedule", [&](int32_t value) {
            {
                std::lock_guard lock(m_mutex);
                m_schedule = value;
            }
            nightLight.emitSignal("scheduleChanged", value);
        });
        for (const char* name : {"enabledChanged", "availableChanged"})
            nightLight.addSignal(name, "b");
        for (const char* name :
             {"scheduleChanged", "customStartChanged", "customEndChanged", "sunsetChanged", "sunriseChanged"})
            nightLight.addSignal(name, "i");
        nightLight.addSignal("temperatureChanged", "d");
        nightLight.publish();

        if (!panel.devicePath.empty())
            m_brightnessDisplays = {std::filesystem::path(panel.devicePath).filename().string() + "-eDP-1"};
        dbus::Object brightness(services.get(), "/org/cutefish/Services/Brightness", "org.cutefish.Services.Brightness");
        brightness.addMethod("displays", [this] { return locked(m_brightnessDisplays); });
        brightness.addMethod("displayBrightness", [](const std::string&) { return int32_t(70); });
        brightness.addMethod("setDisplayBrightness", [](const std::string&, int32_t) {});
        brightness.addSignal("displaysChanged", "");
        brightness.addSignal("displayBrightnessChanged", "si");
        brightness.publish();
        m_owned = services->requestName("org.cutefish.Services") && m_owned;

        ready.set_value();
        loop.run();
    }

    std::thread m_thread;
    EventLoop* m_loop = nullptr;
    LoopHandle m_handle;
    std::function<void()> m_unplug;
    std::function<void(bool)> m_setNightAvailable;
    bool m_owned = false;
    mutable std::mutex m_mutex;
    std::vector<std::vector<Request>> m_requests;
    std::vector<bool> m_previews;
    std::vector<HdrRequest> m_hdrRequests;
    std::vector<std::vector<Placement>> m_placements;
    std::vector<std::string> m_confirmed;
    std::vector<std::string> m_reverted;
    int32_t m_schedule = 0;
    bool m_nightEnabled = false;
    std::vector<std::string> m_brightnessDisplays;
};

// Five seconds, as the services answer on a thread of their own.
bool waitFor(const std::function<bool()>& condition)
{
    return TestDriver::waitFor(condition, 5s);
}

struct DisplayPageTest : ::testing::Test
{
    void SetUp() override
    {
        services = std::make_unique<FakeServices>();
        ASSERT_TRUE(services->owned());
        scenario.emplace("display");
        ASSERT_TRUE(waitFor([this] { return driver().shows("display:name"); }));
    }

    void TearDown() override
    {
        scenario.reset();
        services.reset();
    }

    TestDriver& driver() { return scenario->driver; }
    std::string currentText(const std::string& name)
    {
        const auto* box = driver().find<settings::RowComboBox>(name);
        return box ? box->currentText() : std::string();
    }
    // The row of the combo box's drop-down chosen, as the user picks it.
    void choose(const std::string& name, const std::string& item)
    {
        scrollTo(driver(), "page:display", name);
        driver().click(name);
        driver().choosePopupItem(item);
    }

    std::unique_ptr<FakeServices> services;
    std::optional<Scenario> scenario;
};

} // namespace

TEST_F(DisplayPageTest, NamesTheOnlyScreen)
{
    EXPECT_EQ(driver().texts("display:name"), std::vector<std::string>{"Built-in Display"});
    EXPECT_FALSE(driver().shows("display:tabs"));
    EXPECT_FALSE(driver().shows("display:map"));
    EXPECT_FALSE(driver().shows("display:arrangement"));
    EXPECT_FALSE(driver().shows("display:error"));
    EXPECT_EQ(currentText("display:resolution"), "2160 × 1440 (Recommended)");
    const auto* resolution = driver().find<settings::RowComboBox>("display:resolution");
    ASSERT_NE(resolution, nullptr);
    EXPECT_EQ(resolution->count(), 3);
    EXPECT_EQ(currentText("display:refresh"), "60.00 Hz");
    EXPECT_EQ(currentText("display:scale"), "150% (Recommended)");
    EXPECT_EQ(currentText("display:rotation"), "Normal");
    EXPECT_EQ(driver().shows("display:brightness"), !services->brightnessDisplays().empty());
}

TEST_F(DisplayPageTest, ScaleAppliesAtOnce)
{
    choose("display:scale", "125%");
    ASSERT_TRUE(waitFor([this] { return services->requests().size() == 1; }));
    EXPECT_FALSE(services->previews().front());
    EXPECT_EQ(std::get<3>(services->requests().front().front()), 150u);
    ASSERT_TRUE(waitFor([this] { return currentText("display:scale") == "125%"; }));
}

TEST_F(DisplayPageTest, ResolutionWaitsForConfirmation)
{
    choose("display:resolution", "1920 × 1280");
    ASSERT_TRUE(waitFor([this] { return services->requests().size() == 1; }));
    EXPECT_TRUE(services->previews().front());
    EXPECT_EQ(std::get<2>(services->requests().front().front()).width, 1920);
    // The confirmation opens over the window; Return keeps the mode.
    ASSERT_TRUE(waitFor([this] { return driver().dialog() != nullptr; }));
    auto confirmation = scenario->dialog();
    ASSERT_TRUE(confirmation);
    confirmation->typeKey(key::Return);
    ASSERT_TRUE(waitFor([this] { return services->confirmed().size() == 1; }));
    EXPECT_EQ(services->confirmed().front(), "token-1");
    confirmation.reset();
    ASSERT_TRUE(waitFor([this] { return driver().dialog() == nullptr; }));
    EXPECT_EQ(currentText("display:resolution"), "1920 × 1280");
}

TEST_F(DisplayPageTest, NightLightScheduleRows)
{
    ASSERT_TRUE(waitFor([this] { return driver().shows("display:nightlight-open"); }));
    EXPECT_FALSE(driver().shows("display:schedule"));
    EXPECT_EQ(driver().dialog(), nullptr);
    const auto open = [&] {
        EXPECT_TRUE(scrollTo(driver(), "page:display", "display:nightlight-open"));
        EXPECT_TRUE(driver().click("display:nightlight-open"));
        if (!waitFor([&] { return driver().dialog() != nullptr; }))
            return std::unique_ptr<TestDriver>{};
        return scenario->dialog();
    };
    auto dialog = open();
    ASSERT_TRUE(dialog);
    EXPECT_FALSE(dialog->shows("display:sunset"));
    EXPECT_FALSE(dialog->shows("display:from"));
    // SwitchRow labels do not themselves consume a click. Focus the native
    // switch and use the same keyboard activation available in the dialog.
    auto* control = dialog->find("display:nightlight-switch");
    ASSERT_TRUE(control);
    auto* toggle = dynamic_cast<Switch*>(control);
    if (auto* row = dynamic_cast<SwitchRow*>(control))
        toggle = row->control();
    ASSERT_TRUE(toggle);
    EXPECT_FALSE(toggle->isChecked());
    toggle->setFocus();
    dialog->typeKey(key::Space);
    ASSERT_TRUE(waitFor([this] { return services->nightEnabled(); }));

    const auto chooseSchedule = [&](const char* item) {
        ASSERT_TRUE(dialog->click("display:schedule"));
        ASSERT_TRUE(dialog->choosePopupItem(item));
    };
    chooseSchedule("Sunset to sunrise");
    ASSERT_TRUE(waitFor([&] { return services->schedule() == 1 && dialog->shows("display:sunset"); }));
    // Sunset 18:30 in the session's short time format.
    const std::vector<std::string> sunset = dialog->texts("display:sunset");
    EXPECT_TRUE(std::any_of(sunset.begin(), sunset.end(),
                            [](const std::string& text) { return text.find("30") != std::string::npos; }));
    chooseSchedule("Custom");
    ASSERT_TRUE(waitFor([&] {
        return services->schedule() == 2 && dialog->shows("display:from") && !dialog->shows("display:sunset");
    }));
    ASSERT_TRUE(dialog->click("display:nightlight-done"));
    dialog.reset();
    ASSERT_TRUE(waitFor([&] { return driver().dialog() == nullptr; }));
    EXPECT_FALSE(driver().shows("display:schedule"));

    // Reopening must create a valid dialog again, showing the saved service
    // state rather than a stale default or a second Night Light policy.
    dialog = open();
    ASSERT_TRUE(dialog);
    EXPECT_TRUE(dialog->shows("display:from"));
    EXPECT_FALSE(dialog->shows("display:sunset"));
    auto* schedule = dialog->find<settings::RowComboBox>("display:schedule");
    ASSERT_TRUE(schedule);
    EXPECT_EQ(schedule->currentText(), "Custom");
    auto* reopenedControl = dialog->find("display:nightlight-switch");
    ASSERT_TRUE(reopenedControl);
    auto* reopenedToggle = dynamic_cast<Switch*>(reopenedControl);
    if (auto* row = dynamic_cast<SwitchRow*>(reopenedControl))
        reopenedToggle = row->control();
    ASSERT_TRUE(reopenedToggle);
    EXPECT_TRUE(reopenedToggle->isChecked());
    dialog->typeKey(key::Escape);
    dialog.reset();
    ASSERT_TRUE(waitFor([&] { return driver().dialog() == nullptr; }));
    EXPECT_EQ(services->schedule(), 2);
    EXPECT_TRUE(services->nightEnabled());
}

TEST(DisplaySections, LegacyOutputAndSessionNightLightHaveIndependentAvailability)
{
    FakeServices services;
    ASSERT_TRUE(services.owned());
    Scenario scenario("display");
    auto& driver = scenario.driver;
    ASSERT_TRUE(waitFor([&] { return driver.shows("display:name") && driver.shows("display:nightlight"); }));
    EXPECT_TRUE(driver.shows("display:screen-section"));
    EXPECT_FALSE(driver.shows("display:color-section"));
    EXPECT_FALSE(driver.shows("display:hdr-open"));
    EXPECT_FALSE(driver.shows("display:dim-group"));
    EXPECT_TRUE(driver.shows("display:comfort-section"));
    services.unplugLast();
    ASSERT_TRUE(waitFor([&] { return !driver.shows("display:screen-section"); }));
    EXPECT_TRUE(driver.shows("display:nightlight-open")); // Not tied to output count or color-service availability.
    ASSERT_TRUE(scrollTo(driver, "page:display", "display:nightlight-open"));
    ASSERT_TRUE(driver.click("display:nightlight-open"));
    ASSERT_TRUE(waitFor([&] { return driver.dialog() != nullptr; }));
    auto dialog = scenario.dialog();
    ASSERT_TRUE(dialog);
    EXPECT_TRUE(dialog->shows("display:schedule"));
    ASSERT_TRUE(dialog->click("display:nightlight-done"));
    dialog.reset();
    ASSERT_TRUE(waitFor([&] { return driver.dialog() == nullptr; }));
    services.setNightAvailable(false);
    ASSERT_TRUE(waitFor([&] { return !driver.shows("display:comfort-section"); }));
    services.setNightAvailable(true);
    ASSERT_TRUE(waitFor([&] { return driver.shows("display:comfort-section") && driver.shows("display:nightlight-open"); }));
}

TEST(DisplaySections, GroupsControlsAndRevealsDiagnosticRowsOnDemand)
{
    FakeServices services(FakeServices::Layout::Single, false, FakeServices::ColorApi::BuiltInOnly);
    ASSERT_TRUE(services.owned());
    Scenario scenario("display");
    auto& driver = scenario.driver;
    ASSERT_TRUE(waitFor([&] { return driver.shows("display:dim-slider") && driver.shows("display:nightlight"); }));
    const auto inSection = [&](const char* control, const char* section) {
        for (auto* v = driver.find(control); v; v = v->parent())
            if (v->name() == section)
                return true;
        return false;
    };
    EXPECT_TRUE(inSection("display:resolution", "display:screen-section"));
    EXPECT_TRUE(inSection("display:brightness", "display:screen-section"));
    EXPECT_TRUE(inSection("display:hdr-open", "display:color-section"));
    EXPECT_FALSE(driver.shows("display:hdr-switch"));
    EXPECT_FALSE(driver.shows("display:hdr-white"));
    EXPECT_FALSE(driver.shows("display:hdr-white-slider"));
    EXPECT_FALSE(driver.shows("display:hdr-comparison"));
    EXPECT_TRUE(inSection("display:icc-profile", "display:color-section"));
    EXPECT_TRUE(inSection("display:dim-slider", "display:comfort-section"));
    EXPECT_TRUE(inSection("display:nightlight-open", "display:comfort-section"));
    EXPECT_FALSE(driver.shows("display:schedule"));
    EXPECT_TRUE(driver.shows("display:icc-profile"));
    EXPECT_FALSE(driver.shows("display:icc-choose"));
    EXPECT_FALSE(driver.shows("display:icc-clear"));
    EXPECT_FALSE(driver.shows("display:configured-transport"));
    EXPECT_FALSE(driver.shows("display:color-details"));

    // Optional release captures from the real Settings window and the same
    // isolated service fixture. No assumption of an actual connected panel.
    const auto capture = [&](const char* section, const char* name) {
        if (const char* dir = std::getenv("MEDUSA_SETTINGS_CAPTURE_DIR")) {
            auto* page = driver.find<ScrollView>("page:display");
            ASSERT_TRUE(page);
            const auto start = driver.frame(section).y - driver.frame("page:display").y;
            page->setScrollPosition({0, page->scrollPosition().y + start - SettingsWindow::headerHeight - 12});
            driver.layout();
            EXPECT_TRUE(driver.window().grab().savePng((std::filesystem::path(dir) / name).string()));
        }
    };
    capture("display:screen-section", "screen.png");
    capture("display:color-section", "color.png");
    capture("display:comfort-section", "comfort.png");
    if (const char* dir = std::getenv("MEDUSA_SETTINGS_CAPTURE_DIR")) {
        ASSERT_TRUE(scrollTo(driver, "page:display", "display:nightlight-open"));
        ASSERT_TRUE(driver.click("display:nightlight-open"));
        ASSERT_TRUE(waitFor([&] { return driver.dialog() != nullptr; }));
        auto dialog = scenario.dialog();
        ASSERT_TRUE(dialog);
        EXPECT_TRUE(dialog->window().grab().savePng((std::filesystem::path(dir) / "nightlight-dialog.png").string()));
        ASSERT_TRUE(dialog->click("display:nightlight-done"));
        dialog.reset();
        ASSERT_TRUE(waitFor([&] { return driver.dialog() == nullptr; }));
    }

    ASSERT_TRUE(scrollTo(driver, "page:display", "display:hdr-open"));
    ASSERT_TRUE(driver.click("display:hdr-open"));
    ASSERT_TRUE(waitFor([&] { return driver.shows("page:displayhdr") && driver.shows("display:hdr-switch"); }));
    EXPECT_TRUE(driver.shows("display:hdr-status"));
    EXPECT_TRUE(driver.shows("display:hdr-white")); // Calibration is primary, not a diagnostic.
    EXPECT_TRUE(driver.shows("display:hdr-white-slider"));
    EXPECT_TRUE(driver.shows("display:hdr-comparison"));
    EXPECT_TRUE(driver.shows("display:hdr-sdr-image"));
    EXPECT_TRUE(driver.shows("display:hdr-pq-image")); // May be a truthful placeholder while HDR is off.
    EXPECT_EQ(driver.findAll<NavigationItem>("display:hdr-sample-open").size(), 1u);
    EXPECT_FALSE(driver.shows("display:color-details"));
    EXPECT_FALSE(driver.shows("display:configured-transport"));
    EXPECT_FALSE(driver.shows("display:dim-effective"));
    EXPECT_FALSE(driver.shows("display:dim-slider"));
    EXPECT_FALSE(driver.shows("display:icc-profile"));
    EXPECT_FALSE(driver.shows("display:nightlight-open"));
    if (const char* dir = std::getenv("MEDUSA_SETTINGS_CAPTURE_DIR"))
        EXPECT_TRUE(driver.window().grab().savePng((std::filesystem::path(dir) / "hdr.png").string()));

    ASSERT_TRUE(scrollTo(driver, "page:displayhdr", "display:color-toggle-details"));
    ASSERT_TRUE(driver.click("display:color-toggle-details"));
    EXPECT_TRUE(driver.shows("display:color-details"));
    EXPECT_TRUE(driver.shows("display:configured-transport"));
    EXPECT_FALSE(driver.shows("display:dim-effective")); // No unrelated dim diagnostics on the HDR page.
    ASSERT_TRUE(driver.click("display:color-toggle-details"));
    EXPECT_FALSE(driver.shows("display:configured-transport"));
    EXPECT_TRUE(services.requests().empty());
    EXPECT_TRUE(services.hdrRequests().empty());

    // At the minimum supported Settings width the disclosure remains reachable.
    driver.window().resize({640, 500});
    driver.layout();
    ASSERT_TRUE(scrollTo(driver, "page:displayhdr", "display:color-toggle-details"));
    ASSERT_TRUE(driver.click("display:color-toggle-details"));
    EXPECT_TRUE(driver.shows("display:configured-transport"));
    ASSERT_TRUE(driver.click("window:back"));
    ASSERT_TRUE(waitFor([&] { return driver.shows("page:display") && driver.shows("display:hdr-open"); }));
    EXPECT_FALSE(driver.shows("display:hdr-white"));
}

TEST(DisplaySections, SwitchingOutputDoesNotLeaveStaleColorOrDimmingControls)
{
    FakeServices services(FakeServices::Layout::Extended, false, FakeServices::ColorApi::BuiltInOnly);
    ASSERT_TRUE(services.owned());
    Scenario scenario("display");
    auto& driver = scenario.driver;
    ASSERT_TRUE(waitFor([&] { return driver.shows("display:icc-profile") && driver.shows("display:dim-slider"); }));
    ASSERT_TRUE(driver.chooseSegment("display:tabs", 1));
    ASSERT_TRUE(waitFor([&] { return !driver.shows("display:color-section") && !driver.shows("display:dim-group"); }));
    EXPECT_TRUE(driver.shows("display:comfort-section"));
    EXPECT_TRUE(driver.shows("display:nightlight"));
    ASSERT_TRUE(driver.chooseSegment("display:tabs", 0));
    ASSERT_TRUE(waitFor([&] { return driver.shows("display:icc-profile") && driver.shows("display:dim-slider"); }));
    services.setNightAvailable(false);
    ASSERT_TRUE(waitFor([&] { return !driver.shows("display:nightlight"); }));
    EXPECT_TRUE(driver.shows("display:comfort-section"));
    EXPECT_TRUE(driver.shows("display:dim-slider"));
    EXPECT_TRUE(services.requests().empty());
}

TEST(DisplaySections, HdrPagePinsThePhysicalOutputAcrossHistoryAndRejectsHotplugFallback)
{
    FakeServices services(FakeServices::Layout::Extended, false, FakeServices::ColorApi::BothOutputs);
    ASSERT_TRUE(services.owned());
    Scenario scenario("display");
    auto& driver = scenario.driver;
    ASSERT_TRUE(waitFor([&] { return driver.shows("display:tabs") && driver.shows("display:hdr-open"); }));
    ASSERT_TRUE(driver.chooseSegment("display:tabs", 1));
    ASSERT_TRUE(waitFor([&] { return driver.shows("display:hdr-open"); }));
    ASSERT_TRUE(scrollTo(driver, "page:display", "display:hdr-open"));
    ASSERT_TRUE(driver.click("display:hdr-open"));
    ASSERT_TRUE(waitFor([&] {
        return driver.shows("page:displayhdr") && driver.shows("display:hdr-white")
               && driver.text("display:hdr-white") == "310";
    }));
    auto* hdr = driver.find<SwitchRow>("display:hdr-switch");
    ASSERT_TRUE(hdr);
    ASSERT_TRUE(hdr->control()->isEnabled());
    EXPECT_FALSE(hdr->isChecked());
    driver.setKeyboardFocus(true);
    hdr->control()->setFocus();
    driver.typeKey(key::Space);
    ASSERT_TRUE(waitFor([&] { return services.hdrRequests().size() == 1 && driver.dialog() != nullptr; }));
    const auto requests = services.hdrRequests();
    EXPECT_EQ(requests.front().instance, "test");
    EXPECT_EQ(requests.front().id, "DP-1");
    EXPECT_EQ(requests.front().generation, 1u);
    EXPECT_EQ(requests.front().revision, 1u);
    EXPECT_TRUE(requests.front().hdr);
    EXPECT_EQ(requests.front().white, 310);
    auto confirmation = scenario.dialog();
    ASSERT_TRUE(confirmation);
    ASSERT_TRUE(confirmation->clickText("Keep"));
    confirmation.reset();
    ASSERT_TRUE(waitFor([&] { return services.confirmed().size() == 1 && driver.dialog() == nullptr; }));
    EXPECT_EQ(services.confirmed().front(), "hdr-1");

    ASSERT_TRUE(driver.click("window:back"));
    ASSERT_TRUE(waitFor([&] { return driver.shows("page:display") && driver.shows("display:tabs"); }));
    auto* tabs = driver.find<SegmentedControl>("display:tabs");
    ASSERT_TRUE(tabs);
    EXPECT_EQ(tabs->currentIndex(), 1);
    ASSERT_TRUE(driver.click("window:forward"));
    ASSERT_TRUE(waitFor([&] {
        return driver.shows("page:displayhdr") && driver.shows("display:hdr-white")
               && driver.text("display:hdr-white") == "310";
    }));

    services.unplugLast();
    ASSERT_TRUE(waitFor([&] {
        return driver.shows("page:displayhdr") && driver.shows("display:hdr-choose-output")
               && driver.shows("display:hdr-target-unavailable");
    }));
    // Explicit stale-target presentation proves this is not only the
    // transient loading state. Never fall back silently to the remaining eDP.
    for (const auto* row : driver.findAll<SwitchRow>("display:hdr-switch"))
        EXPECT_FALSE(driver.shows("display:hdr-switch") && row->control()->isEnabled());
    for (const auto* white : driver.findAll<TextField>("display:hdr-white"))
        EXPECT_FALSE(driver.shows("display:hdr-white") && white->isEnabled());
    EXPECT_FALSE(driver.shows("display:hdr-preview-white"));
    EXPECT_FALSE(driver.shows("display:hdr-white-slider"));
    EXPECT_FALSE(driver.shows("display:hdr-comparison"));
    EXPECT_FALSE(driver.shows("display:hdr-reset"));
    EXPECT_EQ(services.hdrRequests().size(), 1u);
    EXPECT_TRUE(services.requests().empty());
}

TEST(DisplaySections, LeavingHdrPageRevertsItsAcknowledgedPreviewWithoutChangingOtherOutputs)
{
    FakeServices services(FakeServices::Layout::Extended, false, FakeServices::ColorApi::BothOutputsHdrExternal);
    ASSERT_TRUE(services.owned());
    Scenario scenario("display");
    auto& driver = scenario.driver;
    const auto openHdr = [&](const char* expectedWhite) {
        EXPECT_TRUE(waitFor([&] { return driver.shows("display:hdr-open"); }));
        EXPECT_TRUE(scrollTo(driver, "page:display", "display:hdr-open"));
        EXPECT_TRUE(driver.click("display:hdr-open"));
        return waitFor([&] {
            return driver.shows("page:displayhdr") && driver.shows("display:hdr-white")
                   && driver.text("display:hdr-white") == expectedWhite;
        });
    };
    ASSERT_TRUE(waitFor([&] { return driver.shows("display:tabs"); }));
    ASSERT_TRUE(driver.chooseSegment("display:tabs", 1));
    ASSERT_TRUE(openHdr("310"));
    auto* oldHdr = driver.find<SwitchRow>("display:hdr-switch");
    ASSERT_TRUE(oldHdr);
    EXPECT_TRUE(oldHdr->isChecked());
    // Reset HDR previews both a disabled transport and default reference
    // white. Start via the actual HDR page so the Screen acquires ownership.
    ASSERT_TRUE(scrollTo(driver, "page:displayhdr", "display:hdr-reset"));
    ASSERT_TRUE(driver.click("display:hdr-reset"));
    ASSERT_TRUE(waitFor([&] { return services.hdrRequests().size() == 1 && driver.dialog() != nullptr; }));
    const auto requested = services.hdrRequests();
    EXPECT_EQ(requested.front().id, "DP-1");
    EXPECT_FALSE(requested.front().hdr);
    EXPECT_EQ(requested.front().white, 203);

    // Explicit non-pointer navigation can close the page even when the
    // confirmation dialog is modal. Its destructor must revert an owned,
    // acknowledged preview; never issue a second preview or keep by itself.
    scenario.settingsWindow().goBack();
    ASSERT_TRUE(waitFor([&] {
        return services.reverted().size() == 1 && driver.dialog() == nullptr && driver.shows("page:display");
    }));
    EXPECT_EQ(services.reverted().front(), "hdr-1");
    EXPECT_TRUE(services.confirmed().empty());
    ASSERT_TRUE(waitFor([&] {
        return driver.shows("display:hdr-open") && driver.find("display:hdr-open")->isEnabled();
    }));
    ASSERT_TRUE(openHdr("310"));
    auto* restoredHdr = driver.find<SwitchRow>("display:hdr-switch");
    ASSERT_TRUE(restoredHdr);
    EXPECT_TRUE(restoredHdr->isChecked());

    ASSERT_TRUE(driver.click("window:back"));
    ASSERT_TRUE(waitFor([&] { return driver.shows("page:display") && driver.shows("display:tabs"); }));
    ASSERT_TRUE(driver.chooseSegment("display:tabs", 0));
    ASSERT_TRUE(openHdr("203"));
    auto* untouchedHdr = driver.find<SwitchRow>("display:hdr-switch");
    ASSERT_TRUE(untouchedHdr);
    EXPECT_FALSE(untouchedHdr->isChecked());
    EXPECT_EQ(services.hdrRequests().size(), 1u);
    EXPECT_EQ(services.reverted().size(), 1u);
    EXPECT_TRUE(services.requests().empty());
}

TEST(DisplaySections, HdrWhiteSliderAndNumericFieldAreLocalDraftsUntilPreview)
{
    FakeServices services(FakeServices::Layout::Extended, false, FakeServices::ColorApi::BothOutputsHdrExternal);
    ASSERT_TRUE(services.owned());
    Scenario scenario("display");
    auto& driver = scenario.driver;
    ASSERT_TRUE(waitFor([&] { return driver.shows("display:tabs"); }));
    ASSERT_TRUE(driver.chooseSegment("display:tabs", 1));
    ASSERT_TRUE(waitFor([&] { return driver.shows("display:hdr-open"); }));
    ASSERT_TRUE(scrollTo(driver, "page:display", "display:hdr-open"));
    ASSERT_TRUE(driver.click("display:hdr-open"));
    ASSERT_TRUE(waitFor([&] {
        return driver.shows("page:displayhdr") && driver.shows("display:hdr-white-slider")
               && driver.shows("display:hdr-white") && driver.text("display:hdr-white") == "310";
    }));

    auto* hdr = driver.find<SwitchRow>("display:hdr-switch");
    auto* slider = driver.find<Slider>("display:hdr-white-slider");
    ASSERT_TRUE(hdr && slider);
    EXPECT_TRUE(hdr->isChecked());
    EXPECT_DOUBLE_EQ(slider->value(), 310.0);
    EXPECT_TRUE(driver.shows("display:hdr-comparison"));
    EXPECT_TRUE(driver.shows("display:hdr-sdr-image"));
    EXPECT_TRUE(driver.shows("display:hdr-pq-image"));
    EXPECT_EQ(driver.findAll<NavigationItem>("display:hdr-sample-open").size(), 1u);

    // Real press/move/release and keyboard events update the numeric draft,
    // not the compositor. The value is rounded to a valid integer nit value.
    ASSERT_TRUE(scrollTo(driver, "page:displayhdr", "display:hdr-white-slider"));
    ASSERT_TRUE(driver.dragSlider("display:hdr-white-slider", (310.0 - 80.0) / 320.0, 0.5));
    const int moved = int(std::lround(slider->value()));
    EXPECT_GE(moved, 80);
    EXPECT_LE(moved, 400);
    EXPECT_NE(moved, 310);
    EXPECT_EQ(driver.text("display:hdr-white"), std::to_string(moved));
    driver.setKeyboardFocus(true);
    ASSERT_TRUE(driver.focus("display:hdr-white-slider"));
    driver.typeKey(key::Right);
    const int keyed = int(std::lround(slider->value()));
    EXPECT_GT(keyed, moved);
    EXPECT_EQ(driver.text("display:hdr-white"), std::to_string(keyed));
    EXPECT_TRUE(services.hdrRequests().empty());
    EXPECT_EQ(driver.dialog(), nullptr);

    ASSERT_TRUE(scrollTo(driver, "page:displayhdr", "display:hdr-white"));
    replaceText(driver, "display:hdr-white", "401");
    EXPECT_TRUE(services.hdrRequests().empty()); // Invalid text is not a display request either.
    replaceText(driver, "display:hdr-white", "340");
    ASSERT_TRUE(waitFor([&] { return driver.text("display:hdr-white") == "340" && slider->value() == 340.0; }));
    // Allow any accidentally installed input/debounce timer to fire. The
    // compositor must not have seen a request until the explicit Preview.
    TestDriver::waitFor([] { return false; }, 300ms);
    ASSERT_TRUE(services.hdrRequests().empty());
    EXPECT_EQ(driver.dialog(), nullptr);

    ASSERT_TRUE(scrollTo(driver, "page:displayhdr", "display:hdr-preview-white"));
    ASSERT_TRUE(driver.click("display:hdr-preview-white"));
    ASSERT_TRUE(waitFor([&] { return services.hdrRequests().size() == 1 && driver.dialog() != nullptr; }));
    const auto requests = services.hdrRequests();
    EXPECT_EQ(requests.front().id, "DP-1");
    EXPECT_EQ(requests.front().instance, "test");
    EXPECT_EQ(requests.front().generation, 1u);
    EXPECT_EQ(requests.front().revision, 1u);
    EXPECT_TRUE(requests.front().hdr);
    EXPECT_EQ(requests.front().white, 340);
    auto confirmation = scenario.dialog();
    ASSERT_TRUE(confirmation);
    ASSERT_TRUE(confirmation->clickText("Revert"));
    confirmation.reset();
    ASSERT_TRUE(waitFor([&] {
        return services.reverted().size() == 1 && driver.dialog() == nullptr
               && driver.text("display:hdr-white") == "310" && slider->value() == 310.0;
    }));
    EXPECT_TRUE(hdr->isChecked());
    EXPECT_EQ(services.reverted().front(), "hdr-1");
    EXPECT_TRUE(services.confirmed().empty());

    // A pending local numeric draft also goes away when the selected output
    // disappears. It must not be committed against the remaining eDP.
    ASSERT_TRUE(scrollTo(driver, "page:displayhdr", "display:hdr-white"));
    replaceText(driver, "display:hdr-white", "350");
    EXPECT_EQ(services.hdrRequests().size(), 1u);
    services.unplugLast();
    ASSERT_TRUE(waitFor([&] {
        return driver.shows("display:hdr-target-unavailable") && driver.shows("display:hdr-choose-output");
    }));
    EXPECT_FALSE(driver.shows("display:hdr-white"));
    EXPECT_FALSE(driver.shows("display:hdr-white-slider"));
    EXPECT_FALSE(driver.shows("display:hdr-preview-white"));
    EXPECT_FALSE(driver.shows("display:hdr-comparison"));
    EXPECT_EQ(services.hdrRequests().size(), 1u);
    EXPECT_TRUE(services.requests().empty());
}

TEST(DisplaySections, OpeningHdrWithoutSelectionNeverChoosesAnOutputSilently)
{
    FakeServices services(FakeServices::Layout::Extended, false, FakeServices::ColorApi::BothOutputs);
    ASSERT_TRUE(services.owned());
    Scenario scenario("displayhdr");
    auto& driver = scenario.driver;
    ASSERT_TRUE(waitFor([&] {
        return driver.shows("page:displayhdr") && driver.shows("display:hdr-target-unavailable")
               && driver.shows("display:hdr-choose-output");
    }));
    EXPECT_FALSE(driver.shows("display:hdr-switch"));
    EXPECT_FALSE(driver.shows("display:hdr-white"));
    EXPECT_FALSE(driver.shows("display:hdr-white-slider"));
    EXPECT_FALSE(driver.shows("display:hdr-comparison"));
    EXPECT_FALSE(driver.shows("display:hdr-preview-white"));
    ASSERT_TRUE(driver.click("display:hdr-choose-output"));
    ASSERT_TRUE(waitFor([&] {
        return driver.shows("page:display") && driver.shows("display:tabs") && driver.shows("display:hdr-open");
    }));
    EXPECT_TRUE(services.hdrRequests().empty());
}

TEST(DisplaySections, UnsupportedHdrCannotOfferEditingControls)
{
    FakeServices services(FakeServices::Layout::Single, false, FakeServices::ColorApi::Unsupported);
    ASSERT_TRUE(services.owned());
    Scenario scenario("display");
    auto& driver = scenario.driver;
    ASSERT_TRUE(waitFor([&] { return driver.shows("display:icc-profile") && driver.shows("display:dim-slider"); }));
    EXPECT_FALSE(driver.shows("display:hdr-switch"));
    EXPECT_FALSE(driver.shows("display:hdr-white"));
    // The informative summary is useful even when HDR cannot be activated.
    ASSERT_TRUE(driver.shows("display:hdr-open"));
    ASSERT_TRUE(scrollTo(driver, "page:display", "display:hdr-open"));
    ASSERT_TRUE(driver.click("display:hdr-open"));
    ASSERT_TRUE(waitFor([&] { return driver.shows("page:displayhdr") && driver.shows("display:hdr-status"); }));
    for (const auto* row : driver.findAll<SwitchRow>("display:hdr-switch"))
        EXPECT_FALSE(driver.shows("display:hdr-switch") && row->control()->isEnabled());
    for (const auto* white : driver.findAll<TextField>("display:hdr-white"))
        EXPECT_FALSE(driver.shows("display:hdr-white") && white->isEnabled());
    EXPECT_FALSE(driver.shows("display:hdr-white-slider"));
    EXPECT_FALSE(driver.shows("display:hdr-comparison"));
    EXPECT_FALSE(driver.shows("display:hdr-sample-open"));
    EXPECT_TRUE(services.hdrRequests().empty());
}

namespace {

PointF centre(RectF rect)
{
    return {rect.x + rect.width / 2, rect.y + rect.height / 2};
}

struct MapDrag
{
    PointF from;
    PointF abovePrimary;
};

void beginMapDrag(TestDriver& driver, PointF grip)
{
    TestInput::press(driver.window(), grip);
    TestInput::movePointer(driver.window(), {grip.x + 6, grip.y});
    driver.layout();
}

MapDrag beginDragAbovePrimary(TestDriver& driver)
{
    driver.layout();
    const PointF grip = centre(driver.frame("display:monitor:2"));
    beginMapDrag(driver, grip);
    const PointF primary = centre(driver.frame("display:monitor:1"));
    const PointF external = centre(driver.frame("display:monitor:2"));
    // The two 1440 × 960 logical rectangles start side by side.
    const double width = external.x - primary.x;
    return {grip, {grip.x - width, grip.y - width * 960 / 1440}};
}

} // namespace

TEST(DisplayArrangement, MapSelectsTheExistingTabWithoutApplying)
{
    FakeServices services(FakeServices::Layout::Extended);
    ASSERT_TRUE(services.owned());
    Scenario scenario("display");
    auto& driver = scenario.driver;
    ASSERT_TRUE(waitFor([&] { return driver.shows("display:monitor:2"); }));
    ASSERT_TRUE(driver.click("display:monitor:2"));
    auto* tabs = driver.find<SegmentedControl>("display:tabs");
    ASSERT_NE(tabs, nullptr);
    EXPECT_EQ(tabs->currentIndex(), 1);
    ASSERT_TRUE(driver.hasFocus("display:map"));
    driver.typeKey(key::Left);
    EXPECT_EQ(tabs->currentIndex(), 0);
    EXPECT_TRUE(services.requests().empty());
}

TEST(DisplayArrangement, RealDragZoomsEveryOutputAboutTheGripWithoutChangingTheLayout)
{
    FakeServices services(FakeServices::Layout::Extended);
    ASSERT_TRUE(services.owned());
    Scenario scenario("display");
    auto& driver = scenario.driver;
    ASSERT_TRUE(waitFor([&] { return driver.shows("display:monitor:2"); }));
    // A number's frame spans the tile minus fixed 4 px insets on both sides.
    const auto number1 = [&] { return driver.frame("display:monitor:1"); };
    const auto number2 = [&] { return driver.frame("display:monitor:2"); };
    const auto first = number1(), second = number2();
    const PointF grip = centre(second);
    TestInput::press(driver.window(), grip);
    driver.layout();
    EXPECT_NEAR(number1().width, first.width, 1); // Selecting a tab alone does not zoom.
    TestInput::movePointer(driver.window(), {grip.x + 6, grip.y});
    driver.layout();
    const double zoom = (number2().width + 8) / (second.width + 8);
    EXPECT_GT(zoom, 1.10);
    EXPECT_LE(zoom, 1.36);
    EXPECT_NEAR(number1().width + 8, (first.width + 8) * zoom, 1);
    EXPECT_NEAR(centre(number1()).x, grip.x + (centre(first).x - grip.x) * zoom, 1);
    EXPECT_NEAR(centre(number2()).x, grip.x, 1); // Still snapped to the original edge.
    driver.typeKey(key::Escape);
    TestInput::release(driver.window(), grip);
    driver.layout();
    EXPECT_NEAR(number1().width, first.width, 1);
    EXPECT_NEAR(centre(number2()).x, grip.x, 1);
    EXPECT_TRUE(services.requests().empty());
}

TEST(DisplayArrangement, AppliesSnappedPlacementOnlyOnRelease)
{
    FakeServices services(FakeServices::Layout::Extended);
    ASSERT_TRUE(services.owned());
    Scenario scenario("display");
    auto& driver = scenario.driver;
    ASSERT_TRUE(waitFor([&] { return driver.shows("display:monitor:2"); }));
    const auto drag = beginDragAbovePrimary(driver);
    TestInput::movePointer(driver.window(), drag.abovePrimary);
    driver.layout();
    EXPECT_TRUE(services.requests().empty());
    EXPECT_LT(centre(driver.frame("display:monitor:2")).y, centre(driver.frame("display:monitor:1")).y);
    TestInput::release(driver.window(), drag.abovePrimary);
    ASSERT_TRUE(waitFor([&] { return services.placements().size() == 1; }));
    const auto placement = services.placements().front();
    ASSERT_EQ(placement.size(), 1u);
    EXPECT_EQ(placement[0].displayId, "DP-1");
    EXPECT_EQ(placement[0].parentId, "eDP-1");
    EXPECT_EQ(placement[0].edge, 0u);
    EXPECT_EQ(placement[0].offset, 0);
    EXPECT_TRUE(services.previews().front());
    ASSERT_TRUE(waitFor([&] { return driver.dialog() != nullptr; }));
    auto confirmation = scenario.dialog();
    ASSERT_TRUE(confirmation);
    confirmation->typeKey(key::Return);
    ASSERT_TRUE(waitFor([&] { return services.confirmed().size() == 1; }));
    ASSERT_TRUE(waitFor([&] {
        return centre(driver.frame("display:monitor:2")).y < centre(driver.frame("display:monitor:1")).y;
    }));
}

TEST(DisplayArrangement, EscapeAndReleaseOutsideTheMapNeverApply)
{
    FakeServices services(FakeServices::Layout::Extended);
    ASSERT_TRUE(services.owned());
    Scenario scenario("display");
    auto& driver = scenario.driver;
    ASSERT_TRUE(waitFor([&] { return driver.shows("display:monitor:2"); }));
    const auto drag = beginDragAbovePrimary(driver);
    TestInput::movePointer(driver.window(), drag.abovePrimary);
    driver.typeKey(key::Escape);
    TestInput::release(driver.window(), drag.abovePrimary);
    EXPECT_NEAR(centre(driver.frame("display:monitor:2")).x, drag.from.x, 1);
    const auto map = driver.frame("display:map");
    TestInput::press(driver.window(), drag.from);
    TestInput::movePointer(driver.window(), drag.abovePrimary);
    TestInput::release(driver.window(), {map.x - 1, drag.from.y});
    EXPECT_NEAR(centre(driver.frame("display:monitor:2")).x, drag.from.x, 1);
    EXPECT_TRUE(services.requests().empty());
}

TEST(DisplayArrangement, RestoresThePreviousLayoutIfTheServiceRejectsIt)
{
    FakeServices services(FakeServices::Layout::Extended, true);
    ASSERT_TRUE(services.owned());
    Scenario scenario("display");
    auto& driver = scenario.driver;
    ASSERT_TRUE(waitFor([&] { return driver.shows("display:monitor:2"); }));
    const auto drag = beginDragAbovePrimary(driver);
    TestInput::movePointer(driver.window(), drag.abovePrimary);
    TestInput::release(driver.window(), drag.abovePrimary);
    ASSERT_TRUE(waitFor([&] { return services.requests().size() == 1 && driver.shows("display:error"); }));
    EXPECT_NEAR(centre(driver.frame("display:monitor:2")).x, drag.from.x, 1);
}

TEST(DisplayArrangement, MirrorGroupHasOneImmovableTileAndTwoTabs)
{
    FakeServices services(FakeServices::Layout::Mirrored);
    ASSERT_TRUE(services.owned());
    Scenario scenario("display");
    auto& driver = scenario.driver;
    ASSERT_TRUE(waitFor([&] { return driver.shows("display:monitor:1"); }));
    EXPECT_FALSE(driver.shows("display:monitor:2"));
    EXPECT_EQ(driver.text("display:monitor:1"), "1 + 2");
    ASSERT_TRUE(driver.chooseSegment("display:tabs", 1));
    const PointF from = centre(driver.frame("display:monitor:1"));
    TestInput::press(driver.window(), from);
    TestInput::movePointer(driver.window(), {from.x + 30, from.y});
    TestInput::release(driver.window(), {from.x + 30, from.y});
    EXPECT_EQ(driver.find<SegmentedControl>("display:tabs")->currentIndex(), 1);
    EXPECT_TRUE(services.requests().empty());
}

TEST(DisplayArrangement, ThreeDisplaysCanAnchorToALaterTabAndRevert)
{
    FakeServices services(FakeServices::Layout::Three);
    ASSERT_TRUE(services.owned());
    Scenario scenario("display");
    auto& driver = scenario.driver;
    ASSERT_TRUE(waitFor([&] { return driver.shows("display:monitor:3"); }));
    const PointF left = centre(driver.frame("display:monitor:2"));
    beginMapDrag(driver, left);
    const PointF middle = centre(driver.frame("display:monitor:1"));
    const PointF right = centre(driver.frame("display:monitor:3"));
    const PointF target{right.x, right.y - (right.x - middle.x) * 960 / 1440};
    TestInput::movePointer(driver.window(), target);
    driver.layout();
    EXPECT_TRUE(services.placements().empty());
    TestInput::release(driver.window(), target);
    ASSERT_TRUE(waitFor([&] { return services.placements().size() == 1 && driver.dialog() != nullptr; }));
    const auto placements = services.placements().front();
    ASSERT_EQ(placements.size(), 2u);
    EXPECT_EQ(placements[0].displayId, "DP-2");
    EXPECT_EQ(placements[0].parentId, "eDP-1");
    EXPECT_EQ(placements[1].displayId, "DP-1");
    EXPECT_EQ(placements[1].parentId, "DP-2");
    EXPECT_EQ(placements[1].edge, 0u);
    EXPECT_NEAR(centre(driver.frame("display:monitor:2")).x, centre(driver.frame("display:monitor:3")).x, 1);
    auto confirmation = scenario.dialog();
    ASSERT_TRUE(confirmation);
    ASSERT_TRUE(confirmation->clickText("Revert"));
    ASSERT_TRUE(waitFor([&] { return driver.dialog() == nullptr; }));
    EXPECT_NEAR(centre(driver.frame("display:monitor:2")).x, left.x, 1);
}

TEST(DisplayArrangement, UnpluggingDuringADragDiscardsThePreview)
{
    FakeServices services(FakeServices::Layout::Extended);
    ASSERT_TRUE(services.owned());
    Scenario scenario("display");
    auto& driver = scenario.driver;
    ASSERT_TRUE(waitFor([&] { return driver.shows("display:monitor:2"); }));
    const auto drag = beginDragAbovePrimary(driver);
    TestInput::movePointer(driver.window(), drag.abovePrimary);
    services.unplugLast();
    ASSERT_TRUE(waitFor([&] { return !driver.shows("display:map") && driver.shows("display:name"); }));
    TestInput::release(driver.window(), drag.abovePrimary);
    EXPECT_TRUE(services.requests().empty());
}

TEST(DisplayArrangement, CanReachTheFarEdgeWhenDraggingByTheSideOfATile)
{
    FakeServices services(FakeServices::Layout::Extended);
    ASSERT_TRUE(services.owned());
    Scenario scenario("display");
    auto& driver = scenario.driver;
    ASSERT_TRUE(waitFor([&] { return driver.shows("display:monitor:2"); }));
    const PointF primary = centre(driver.frame("display:monitor:1"));
    const PointF external = centre(driver.frame("display:monitor:2"));
    const double width = external.x - primary.x;
    const PointF from{external.x - 0.44 * width, external.y};
    beginMapDrag(driver, from);
    const double dragWidth = centre(driver.frame("display:monitor:2")).x - centre(driver.frame("display:monitor:1")).x;
    const PointF target{from.x - 2 * dragWidth, from.y};
    EXPECT_TRUE(driver.frame("display:map").contains(target));
    TestInput::movePointer(driver.window(), target);
    TestInput::release(driver.window(), target);
    ASSERT_TRUE(waitFor([&] { return services.placements().size() == 1; }));
    const auto placement = services.placements().front();
    ASSERT_EQ(placement.size(), 1u);
    EXPECT_EQ(placement[0].edge, 3u);
    EXPECT_EQ(placement[0].offset, 0);
}
