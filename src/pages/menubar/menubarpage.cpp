// SPDX-FileCopyrightText: 2026 Reion Wong <reionwong@gmail.com>
// SPDX-License-Identifier: BSD-3-Clause

#include <algorithm>
#include <cmath>
#include <memory>
#include <string>
#include <vector>

#include "base/dbus.h"
#include "base/i18n.h"
#include "base/paths.h"
#include "base/settings.h"
#include "ui/check_box.h"
#include "ui/layout.h"
#include "ui/slider.h"
#include "ui/switch.h"
#include "widgets/card.h"
#include "widgets/listrow.h"
#include "widgets/rowicon.h"
#include "widgets/rowcombobox.h"
#include "widgets/sections.h"
#include "widgets/sliderrow.h"
#include "window/page.h"
#include "window/pagelist.h"
#include "window/settingswindow.h"

using namespace cutefish::base;
using namespace cutefish::ui;
using cutefish::i18n::tr;

namespace settings {

namespace {

// Which controls the menu bar shows and whether it has a background: read
// from the shell's file, changed through the menu bar, which owns that file.
class MenuBarSettings
{
public:
    // The names org.cutefish.MenuBar takes.
    static constexpr const char* kWiFi = "wifi";
    static constexpr const char* kBattery = "battery";
    static constexpr const char* kSound = "sound";
    static constexpr const char* kBluetooth = "bluetooth";

    MenuBarSettings()
        : m_menuBar(dbus::Connection::session(), "org.cutefish.MenuBar", "/MenuBar", "org.cutefish.MenuBar")
    {
        const Settings shell(paths::cutefishConfig("shell"));
        m_wifi = shell.boolValue("MenuBar/ShowWiFi", true);
        m_battery = shell.boolValue("MenuBar/ShowBattery", true);
        m_sound = shell.boolValue("MenuBar/ShowSound", true);
        m_bluetooth = shell.boolValue("MenuBar/ShowBluetooth", false);
        m_background = shell.boolValue("MenuBar/ShowBackground", false);
        m_gradient = shell.boolValue("MenuBar/BackgroundGradient", false);
        const std::string tone = shell.stringValue("MenuBar/BackgroundTone", "wallpaper");
        m_tone = tone == "light" ? 1 : tone == "dark" ? 2 : 0;
        m_opacity = int(std::clamp<int64_t>(shell.intValue("MenuBar/BackgroundOpacity", 60), 20, 100));
        m_clockDate = shell.boolValue("MenuBar/ShowClockDate", true);
        m_clockSeconds = shell.boolValue("MenuBar/ShowClockSeconds", false);
    }

    bool isControlShown(const std::string& control) const
    {
        if (control == kWiFi)
            return m_wifi;
        if (control == kBattery)
            return m_battery;
        if (control == kSound)
            return m_sound;
        if (control == kBluetooth)
            return m_bluetooth;
        return false;
    }

    void setControlShown(const std::string& control, bool shown)
    {
        bool* value = control == kWiFi        ? &m_wifi
                      : control == kBattery   ? &m_battery
                      : control == kSound     ? &m_sound
                      : control == kBluetooth ? &m_bluetooth
                                              : nullptr;
        if (!value || *value == shown)
            return;
        m_menuBar.send("setControlShown", control, shown);
        *value = shown;
    }

    bool isBackgroundShown() const { return m_background; }
    void setBackgroundShown(bool shown)
    {
        if (m_background == shown)
            return;
        m_menuBar.send("setBackgroundShown", shown);
        m_background = shown;
    }

    bool backgroundGradient() const { return m_gradient; }
    void setBackgroundGradient(bool enabled)
    {
        if (m_gradient != enabled) {
            m_menuBar.send("setBackgroundGradient", enabled);
            m_gradient = enabled;
        }
    }

    int toneIndex() const { return m_tone; }
    void setToneIndex(int index)
    {
        static constexpr const char* tones[] = {"wallpaper", "light", "dark"};
        if (index >= 0 && index < 3 && index != m_tone) {
            m_menuBar.send("setBackgroundTone", std::string(tones[index]));
            m_tone = index;
        }
    }
    int backgroundOpacity() const { return m_opacity; }
    void setBackgroundOpacity(int value)
    {
        if (m_opacity != value) {
            m_menuBar.send("setBackgroundOpacity", int32_t(value));
            m_opacity = value;
        }
    }
    bool clockDateShown() const { return m_clockDate; }
    void setClockDateShown(bool shown)
    {
        m_menuBar.send("setClockDateShown", shown);
        m_clockDate = shown;
    }
    bool clockSecondsShown() const { return m_clockSeconds; }
    void setClockSecondsShown(bool shown)
    {
        m_menuBar.send("setClockSecondsShown", shown);
        m_clockSeconds = shown;
    }

private:
    dbus::Proxy m_menuBar;
    bool m_wifi = true;
    bool m_battery = true;
    bool m_sound = true;
    bool m_bluetooth = false;
    bool m_background = false;
    bool m_gradient = false;
    int m_tone = 0;
    int m_opacity = 60;
    bool m_clockDate = true;
    bool m_clockSeconds = false;
};

// A check box, the control's tile and its name; a click anywhere on the row
// turns the control on or off.
class ControlRow : public ListRow
{
public:
    ControlRow(std::string text, std::string glyph, Color tint)
        : ListRow(std::move(text))
    {
        RowLayout* leading = setLeading<RowLayout>();
        leading->setSpacing(12);
        m_checkBox = leading->addChild<CheckBox>();
        m_checkBox->setName("menubar:check");
        m_checkBox->setPadding({});
        m_checkBox->onToggled = [this](bool checked) {
            if (onToggled)
                onToggled(checked);
        };
        m_icon = leading->addChild<RowIcon>(std::move(glyph), tint);
        onClicked = [this] {
            m_checkBox->setChecked(!m_checkBox->isChecked());
            if (onToggled)
                onToggled(m_checkBox->isChecked());
        };
    }

    void setChecked(bool checked) { m_checkBox->setChecked(checked); }

    std::function<void(bool checked)> onToggled;

protected:
    void enabledChanged() override
    {
        m_icon->setOpacity(isEnabled() ? 1 : 0.4);
        ListRow::enabledChanged();
    }

private:
    CheckBox* m_checkBox;
    RowIcon* m_icon;
};

class MenuBarPage : public Page
{
public:
    explicit MenuBarPage(SettingsWindow& window)
        : Page(window, tr("Menu Bar"))
    {
        Card* appearance = content()->addChild<Card>(Card::Style::List);
        SwitchRow* background = appearance->addChild<SwitchRow>(tr("Show menu bar background"));
        background->setName("menubar:background");
        background->control()->setName("menubar:backgroundSwitch");
        background->setChecked(m_settings.isBackgroundShown());
        SwitchRow* gradient = appearance->addChild<SwitchRow>(tr("Fade to transparent at the bottom"));
        gradient->control()->setName("menubar:gradientSwitch");
        gradient->setChecked(m_settings.backgroundGradient());
        gradient->setVisible(m_settings.isBackgroundShown());
        gradient->onToggled = [this](bool enabled) { m_settings.setBackgroundGradient(enabled); };
        ComboRow* tone = appearance->addChild<ComboRow>(tr("Background tint"));
        tone->control()->setName("menubar:tint");
        tone->control()->setItems(std::vector<std::string>{tr("Match wallpaper"), tr("Light"), tr("Dark")});
        tone->control()->setCurrentIndex(m_settings.toneIndex());
        tone->control()->onActivated = [this](int index) { m_settings.setToneIndex(index); };
        tone->setVisible(m_settings.isBackgroundShown());
        SliderRow* opacity = appearance->addChild<SliderRow>(tr("Background opacity"));
        opacity->setName("menubar:opacity");
        opacity->slider()->setName("menubar:opacitySlider");
        opacity->setRange(20, 100);
        opacity->setStepSize(1);
        opacity->slider()->setSnapMode(Slider::SnapMode::SnapAlways);
        opacity->setCaptions("20%", "100%");
        opacity->setValue(m_settings.backgroundOpacity());
        opacity->setVisible(m_settings.isBackgroundShown());
        opacity->onMoved = [this, opacity](double value) {
            m_settings.setBackgroundOpacity(int(std::lround(value)));
            opacity->setValue(m_settings.backgroundOpacity());
        };
        background->onToggled = [this, opacity, tone, gradient](bool checked) {
            m_settings.setBackgroundShown(checked);
            opacity->setVisible(checked);
            tone->setVisible(checked);
            gradient->setVisible(checked);
        };

        Section* controls = content()->addChild<Section>(tr("Menu Bar Controls"));
        Card* list = controls->addChild<Card>(Card::Style::List);
        addControl(window, list, MenuBarSettings::kWiFi, "wlan");
        addControl(window, list, MenuBarSettings::kBluetooth, "bluetooth");
        addControl(window, list, MenuBarSettings::kBattery, "battery");
        addControl(window, list, MenuBarSettings::kSound, "sound");

        Section* clock = content()->addChild<Section>(tr("Clock"));
        Card* clockOptions = clock->addChild<Card>(Card::Style::List);
        SwitchRow* date = clockOptions->addChild<SwitchRow>(tr("Show date"));
        date->control()->setName("menubar:clockDateSwitch");
        date->setChecked(m_settings.clockDateShown());
        date->onToggled = [this](bool shown) { m_settings.setClockDateShown(shown); };
        SwitchRow* seconds = clockOptions->addChild<SwitchRow>(tr("Show seconds"));
        seconds->control()->setName("menubar:clockSecondsSwitch");
        seconds->setChecked(m_settings.clockSecondsShown());
        seconds->onToggled = [this](bool shown) { m_settings.setClockSecondsShown(shown); };
    }

private:
    void addControl(SettingsWindow& window, Card* list, const char* control, const std::string& pageId)
    {
        const PageInfo* page = findPage(pageId);
        if (!page)
            return;
        ControlRow* row = list->addChild<ControlRow>(tr(page->title.c_str()), page->icon, page->iconColor);
        row->setName(std::string("menubar:") + control);
        row->setChecked(m_settings.isControlShown(control));
        row->onToggled = [this, control](bool checked) { m_settings.setControlShown(control, checked); };
        if (!page->watchAvailability)
            return;
        row->setEnabled(page->initiallyAvailable);
        m_watches.push_back(page->watchAvailability(window, [row](bool available) { row->setEnabled(available); }));
    }

    MenuBarSettings m_settings;
    std::vector<std::unique_ptr<AvailabilityWatch>> m_watches;
};

} // namespace

static const PageRegistration registration("menubar", [](SettingsWindow& window) -> std::unique_ptr<Page> {
    return std::make_unique<MenuBarPage>(window);
});

} // namespace settings
