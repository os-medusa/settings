// SPDX-FileCopyrightText: 2026 Reion Wong <reionwong@gmail.com>
// SPDX-License-Identifier: BSD-3-Clause

#include <gtest/gtest.h>

#include <chrono>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "base/i18n.h"
#include "ui/row_combo_box.h"
#include "ui/switch.h"
#include "widgets/sliderrow.h"
#include "scenario.h"
#include "service_thread.h"

using namespace cutefish::base;
using namespace cutefish::ui;
using settings::testing::ServiceThread;

namespace {

struct FakeMenuBar
{
    std::mutex mutex;
    std::vector<std::pair<std::string, bool>> calls;
};

} // namespace

TEST(MenuBarPage, ListsTheControls)
{
    Scenario scenario("menubar");
    TestDriver& driver = scenario.driver;
    EXPECT_EQ(driver.countShown("menubar:check"), 4u);
    for (const char* control : {"wifi", "bluetooth", "battery", "sound"})
        EXPECT_TRUE(driver.shows(std::string("menubar:") + control));
}

TEST(MenuBarPage, AClickOnAnAvailableRowTellsTheMenuBar)
{
    if (!settings::testing::hasSessionBus())
        GTEST_SKIP() << "no session bus";
    FakeMenuBar fake;
    ServiceThread service("org.cutefish.MenuBar", [&fake](dbus::Connection& bus) {
        auto object = std::make_shared<dbus::Object>(&bus, "/MenuBar", "org.cutefish.MenuBar");
        object->addMethod("setControlShown", [&fake](const std::string& control, bool shown) {
            std::lock_guard guard(fake.mutex);
            fake.calls.emplace_back(control, shown);
        });
        object->publish();
        return object;
    });
    ASSERT_TRUE(service.start());

    Scenario scenario("menubar");
    TestDriver& driver = scenario.driver;
    // The private bus has no BlueZ: the Bluetooth row is greyed out and
    // takes no clicks, while Sound, which needs no hardware, does.
    const View* bluetooth = driver.find("menubar:bluetooth");
    ASSERT_NE(bluetooth, nullptr);
    ASSERT_TRUE(TestDriver::waitFor([&] { return !bluetooth->isEnabled(); }));
    driver.click("menubar:bluetooth");
    driver.click("menubar:sound");
    ASSERT_TRUE(TestDriver::waitFor([&] {
        std::lock_guard guard(fake.mutex);
        return !fake.calls.empty();
    }));
    TestDriver::waitFor([] { return false; }, std::chrono::milliseconds(100));
    std::lock_guard guard(fake.mutex);
    ASSERT_EQ(fake.calls.size(), 1u);
    EXPECT_EQ(fake.calls[0].first, "sound");
}

TEST(MenuBarPage, TheBackgroundSwitchTellsTheMenuBar)
{
    if (!settings::testing::hasSessionBus())
        GTEST_SKIP() << "no session bus";
    std::mutex mutex;
    std::vector<bool> calls;
    ServiceThread service("org.cutefish.MenuBar", [&](dbus::Connection& bus) {
        auto object = std::make_shared<dbus::Object>(&bus, "/MenuBar", "org.cutefish.MenuBar");
        object->addMethod("setBackgroundShown", [&](bool shown) {
            std::lock_guard guard(mutex);
            calls.push_back(shown);
        });
        object->publish();
        return object;
    });
    ASSERT_TRUE(service.start());

    Scenario scenario("menubar");
    TestDriver& driver = scenario.driver;
    ASSERT_TRUE(driver.shows("menubar:background"));
    driver.click("menubar:backgroundSwitch");
    ASSERT_TRUE(TestDriver::waitFor([&] {
        std::lock_guard guard(mutex);
        return !calls.empty();
    }));
    std::lock_guard guard(mutex);
    EXPECT_EQ(calls.size(), 1u);
}

TEST(MenuBarPage, ClockSwitchesAndOpacitySliderCallTheShell)
{
    if (!settings::testing::hasSessionBus())
        GTEST_SKIP() << "no session bus";
    std::mutex mutex;
    std::vector<std::pair<std::string, bool>> changes;
    int opacity = -1;
    std::string tint;
    ServiceThread service("org.cutefish.MenuBar", [&](dbus::Connection& bus) {
        auto object = std::make_shared<dbus::Object>(&bus, "/MenuBar", "org.cutefish.MenuBar");
        for (const std::string method : {"setClockDateShown", "setClockSecondsShown", "setBackgroundGradient"})
            object->addMethod(method, [&, method](bool shown) {
                std::lock_guard guard(mutex);
                changes.emplace_back(method, shown);
            });
        object->addMethod("setBackgroundShown", [](bool) {});
        object->addMethod("setBackgroundTone", [&](const std::string& value) {
            std::lock_guard guard(mutex);
            tint = value;
        });
        object->addMethod("setBackgroundOpacity", [&](int32_t percent) {
            std::lock_guard guard(mutex);
            opacity = percent;
        });
        object->publish();
        return object;
    });
    ASSERT_TRUE(service.start());
    Scenario scenario("menubar");
    auto& driver = scenario.driver;
    const auto* date = driver.find<Switch>("menubar:clockDateSwitch");
    const auto* seconds = driver.find<Switch>("menubar:clockSecondsSwitch");
    ASSERT_NE(date, nullptr);
    ASSERT_NE(seconds, nullptr);
    const bool newDate = !date->isChecked();
    const bool newSeconds = !seconds->isChecked();
    driver.click("menubar:clockDateSwitch");
    driver.click("menubar:clockSecondsSwitch");
    const auto* background = driver.find<Switch>("menubar:backgroundSwitch");
    ASSERT_NE(background, nullptr);
    if (background->isChecked())
        driver.click("menubar:backgroundSwitch");
    EXPECT_FALSE(driver.shows("menubar:opacity"));
    EXPECT_FALSE(driver.shows("menubar:tint"));
    EXPECT_FALSE(driver.shows("menubar:gradientSwitch"));
    driver.click("menubar:backgroundSwitch");
    ASSERT_TRUE(driver.shows("menubar:opacity"));
    const auto* gradient = driver.find<Switch>("menubar:gradientSwitch");
    ASSERT_NE(gradient, nullptr);
    const bool newGradient = !gradient->isChecked();
    ASSERT_TRUE(driver.click("menubar:gradientSwitch"));
    const auto* combo = driver.find<RowComboBox>("menubar:tint");
    ASSERT_NE(combo, nullptr);
    ASSERT_EQ(combo->count(), 3);
    const int target = combo->currentIndex() == 2 ? 1 : 2;
    ASSERT_TRUE(driver.click("menubar:tint"));
    ASSERT_TRUE(driver.choosePopupItem(cutefish::i18n::tr(target == 2 ? "Dark" : "Light")));
    ASSERT_TRUE(driver.dragSlider("menubar:opacity", 0.4, 1.0));
    ASSERT_TRUE(TestDriver::waitFor([&] {
        std::lock_guard guard(mutex);
        return opacity == 100 && tint == (target == 2 ? "dark" : "light") && changes.size() >= 3;
    }));
    ASSERT_TRUE(driver.click("menubar:tint"));
    ASSERT_TRUE(driver.choosePopupItem(cutefish::i18n::tr("Follow system theme")));
    EXPECT_EQ(combo->currentText(), cutefish::i18n::tr("Follow system theme"));
    EXPECT_EQ(combo->currentIndex(), 0);
    ASSERT_TRUE(TestDriver::waitFor([&] {
        std::lock_guard guard(mutex);
        return tint == "system";
    }));
    // SliderRow settles 300 ms after the final drag; the thumb must stay at
    // the selected value rather than jumping to the initial one.
    TestDriver::waitFor([] { return false; }, std::chrono::milliseconds(500));
    const auto* slider = driver.find<settings::SliderRow>("menubar:opacity");
    ASSERT_NE(slider, nullptr);
    EXPECT_EQ(slider->value(), 100);
    std::lock_guard guard(mutex);
    const std::vector<std::pair<std::string, bool>> expected = {
        {"setClockDateShown", newDate}, {"setClockSecondsShown", newSeconds}, {"setBackgroundGradient", newGradient}};
    EXPECT_EQ(changes, expected);
}
