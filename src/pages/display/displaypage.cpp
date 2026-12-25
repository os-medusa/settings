// SPDX-FileCopyrightText: 2026 Reion Wong <reionwong@gmail.com>
// SPDX-License-Identifier: BSD-3-Clause

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "base/dbus.h"
#include "base/i18n.h"
#include "base/locale.h"
#include "base/signal.h"
#include "base/timer.h"
#include "cutefish/display/night_light.h"
#include "cutefish/display/screen.h"
#include "brightnessstate.h"
#include "displaymap.h"
#include "colorpanel.h"
#include "ui/dialog_window.h"
#include "ui/label.h"
#include "ui/cell_layout.h"
#include "ui/segmented_control.h"
#include "ui/slider.h"
#include "ui/switch.h"
#include "ui/text_field.h"
#include "widgets/card.h"
#include "widgets/formdialog.h"
#include "widgets/listrow.h"
#include "widgets/metrics.h"
#include "widgets/rowcombobox.h"
#include "widgets/sections.h"
#include "widgets/sliderrow.h"
#include "window/page.h"
#include "window/pagelist.h"
#include "window/settingswindow.h"

using namespace cutefish;
using namespace cutefish::display;
using namespace cutefish::ui;
using namespace std::chrono_literals;
using cutefish::i18n::format;
using cutefish::i18n::tr;
using cutefish::i18n::trc;
using cutefish::i18n::trn;

namespace settings {

// A time of day in the user's short time format, such as "6:00 PM".
static std::string timeOfDay(int minutes)
{
    return base::Locale::system().toString(base::ClockTime{minutes / 60, minutes % 60},
                                           base::Locale::FormatType::Short);
}

static std::string percent(double scale)
{
    // TRANSLATORS: a percentage, such as "92%".
    return format(tr("{percent}%"), {{"percent", std::to_string(int(std::lround(scale * 100)))}});
}

// A menu item marked as the best choice for the screen.
static std::string recommended(const std::string& item)
{
    return format(tr("{item} (Recommended)"), {{"item", item}});
}

namespace {

// Brightness of one display, addressed by its DRM connector name ("card0-eDP-1").
class Brightness
{
public:
    Brightness()
        : m_service(base::dbus::Connection::session(), "org.cutefish.Services", "/org/cutefish/Services/Brightness",
                    "org.cutefish.Services.Brightness")
    {
        if (auto* bus = m_service.connection()) {
            m_watch = bus->watchName(m_service.service(), [this](const std::string& owner) {
                refresh(!owner.empty());
            });
        }
        m_matches.push_back(m_service.onSignal("displaysChanged", [this](const base::dbus::Message&) {
            // An unplug/replug can reuse the same connector name.
            refresh();
        }));
        m_matches.push_back(
                m_service.onSignal("displayBrightnessChanged", [this](const base::dbus::Message& message) {
                    std::string display;
                    int32_t value = 0;
                    if (message.read(display, value) && display == m_state.id()
                        && m_state.observe(value))
                        changed.emit();
                }));
    }

    void setDisplay(const std::string& display)
    {
        if (m_state.select(display))
            refresh();
    }

    bool available() const { return m_state.value().has_value(); }
    int value() const { return m_state.value().value_or(0); }
    bool pending() const { return m_state.pending(); }
    bool edit(int value) { return m_state.edit(value); }

    void flush()
    {
        if (const auto write = m_state.take())
            m_service.send("setDisplayBrightness", write->first, int32_t(write->second));
    }

    base::Signal<> changed;

private:
    void refresh(bool readValue = true)
    {
        // Topology and service-owner changes invalidate queued gestures, even if
        // the connector name (or its reported percentage) is unchanged.
        m_state.observe(std::nullopt);
        if (readValue && !m_state.id().empty()) {
            const auto displays = m_service.call("displays").value<std::vector<std::string>>();
            if (displays && std::find(displays->begin(), displays->end(), m_state.id()) != displays->end())
                m_state.observe(m_service.call("displayBrightness", m_state.id()).value<int32_t>());
        }
        changed.emit();
    }

    BrightnessState m_state;
    base::dbus::Proxy m_service;
    std::vector<base::dbus::Match> m_matches;
    base::dbus::NameWatch m_watch;
};

// A row whose control spans half of it, as the Qt version's RowSlider and
// position fields did; the label takes the rest.
class HalfRow : public ListRow
{
public:
    using ListRow::ListRow;

    void setControl(View* control) { m_control = control; }

protected:
    void layout() override
    {
        const double width = std::round((geometry().width - 2 * metrics::cardHorizontalPadding) / 2);
        if (m_control && m_control->layoutHints().preferredWidth != width)
            m_control->setLayoutHints({.preferredWidth = width});
        ListRow::layout();
    }

private:
    View* m_control = nullptr;
};

// An integer field that applies on Return or when focus leaves it, keeping
// only what an integer can hold.
class NumberField : public TextField
{
public:
    NumberField()
    {
        onTextChanged = [this] {
            std::string kept;
            for (char c : text()) {
                if ((c >= '0' && c <= '9') || (c == '-' && kept.empty()))
                    kept += c;
            }
            if (kept != text())
                setText(kept);
        };
        onAccepted = [this] { finish(); };
    }

    std::function<void(int)> onEditingFinished;

protected:
    void focusOut() override
    {
        TextField::focusOut();
        finish();
    }

private:
    void finish()
    {
        try {
            const int value = std::stoi(text());
            if (value >= -32768 && value <= 32768 && onEditingFinished)
                onEditingFinished(value);
        } catch (...) {
        }
    }
};

// The half-hour steps of a day; a time set some other way shows as the nearest.
class TimeComboBox : public RowComboBox
{
public:
    TimeComboBox()
    {
        std::vector<std::string> times;
        for (int step = 0; step < 48; ++step)
            times.push_back(timeOfDay(step * 30));
        setItems(std::move(times));
        onActivated = [this](int index) {
            if (onPicked)
                onPicked(index * 30);
        };
    }

    void setMinutes(int minutes) { setCurrentIndex(int(std::lround(minutes / 30.0)) % 48); }

    std::function<void(int minutes)> onPicked;
};

class DisplayPage : public Page
{
public:
    explicit DisplayPage(SettingsWindow& window)
        : Page(window, tr("Display"))
    {
        m_screens = content()->addChild<Section>(tr("Screen"));
        m_screens->setName("display:screen-section");
        m_screens->setSpacing(metrics::sectionLabelSpacing);
        m_screens->setLayoutHints({.fillWidth = true});
        m_mapCard = m_screens->addChild<Card>();
        m_map = m_mapCard->addChild<DisplayMap>();
        m_map->onSelected = [this](int row) {
            m_screenTabs->setCurrentIndex(row, true);
            updateScreens();
        };
        m_map->onMoved = [this](const std::string& id, displaygeometry::Point position) {
            applyMapPosition(id, position);
        };
        // A single screen is named; several are picked between here.
        m_screenName = m_screens->addChild<Footnote>();
        m_screenName->setName("display:name");
        m_screenTabs = m_screens->addChild<SegmentedControl>();
        m_screenTabs->setName("display:tabs");
        m_screenTabs->setLayoutHints({.fillWidth = true});
        m_screenTabs->onCurrentChanged = [this](int) { updateScreens(); };
        // The ListView's delegate: a layout as wide as the page, as tall as it needs.
        m_screenPage = m_screens->addChild<ColumnLayout>();
        m_screenPage->setSpacing(metrics::cardSpacing);
        m_screenPage->setLayoutHints({.fillWidth = true});
        buildModes();
        buildArrangement();

        m_errorCard = content()->addChild<Card>();
        m_errorCard->setName("display:error");
        m_error = m_errorCard->addChild<Label>();
        m_error->setWrap(true);
        m_error->setLayoutHints({.fillWidth = true});

        m_colorPanel = content()->addChild<OutputColorPanel>(&m_screen.client(), &settingsWindow().window());
        buildNightLight();

        m_brightnessTimer.setSingleShot(true);
        m_brightnessTimer.setInterval(100ms);
        m_brightnessTimer.onTimeout = [this] { m_brightness.flush(); };
        m_temperatureTimer.setSingleShot(true);
        m_temperatureTimer.setInterval(100ms);
        m_temperatureTimer.onTimeout = [this] { m_nightLight.setTemperature(m_pendingTemperature); };

        m_subscriptions.push_back(m_screen.stateChanged.connect([this] { updateScreens(); }));
        m_subscriptions.push_back(m_screen.outputModel().rowsChanged.connect([this] { updateScreens(); }));
        m_subscriptions.push_back(m_screen.outputModel().changed.connect([this] { updateScreens(); }));
        m_subscriptions.push_back(m_brightness.changed.connect([this] { updateBrightness(); }));
        m_subscriptions.push_back(m_nightLight.changed.connect([this] { updateNightLight(); }));
        updateScreens();
        updateNightLight();
    }

    ~DisplayPage() override
    {
        m_subscriptions.clear();
        finishNightLightEdit();
    }

private:
    OutputModel& outputs() { return m_screen.outputModel(); }
    int currentRow() const { return std::max(0, m_screenTabs->currentIndex()); }

    void applyMapPosition(const std::string& moved, displaygeometry::Point position)
    {
        // A map drag already specifies an exact geometry. OutputModel's
        // manual position editor infers placements in row order; that can
        // move a different screen if the chosen neighbour is in a later tab.
        // Send the exact tree through the existing versioned preview API.
        const auto& state = m_screen.client().state();
        if (!m_screen.client().available() || !state.previewToken.empty()
            || !m_screen.available() || m_screen.busy() || m_screen.pendingConfirmation())
            return;

        const auto& model = outputs();
        const auto requests = model.requests();
        const auto stale = [this] {
            m_layoutError = tr("Displays changed while arranging them. Try again.");
            updateScreens();
        };
        std::vector<displaygeometry::Rect> boxes;
        std::vector<std::string> ids;
        const std::string primary = model.primary();
        std::size_t root = state.logical.size();
        bool foundMoved = false;
        for (const auto& logical : state.logical) {
            if (logical.destinations.empty())
                return stale();
            const std::string& id = logical.destinations.front();
            int row = 0;
            while (row < model.count() && model.id(row) != id)
                ++row;
            const auto request = std::find_if(requests.begin(), requests.end(),
                                              [&](const auto& candidate) { return candidate.id == id; });
            // Check that the model agrees with the committed topology and
            // geometry before applying a drag, including changes to the origin.
            if (row == model.count() || request == requests.end() || !model.isEnabled(row)
                || model.replicationSourceIndex(row) > 0 || model.isPrimary(row) != logical.primary
                || model.position(row) != OutputModel::Point{logical.x, logical.y}
                || displaygeometry::logicalSize(request->mode.width, request->mode.height, request->scale120,
                                                request->rotation)
                           != displaygeometry::Size{logical.width, logical.height})
                return stale();
            if (id == primary)
                root = ids.size();
            ids.push_back(id);
            boxes.push_back({{logical.x, logical.y}, {logical.width, logical.height}});
            if (id == moved) {
                boxes.back().position = position;
                foundMoved = true;
            }
        }
        std::size_t independent = 0;
        for (int row = 0; row < model.count(); ++row) {
            if (model.isEnabled(row) && model.replicationSourceIndex(row) == 0)
                ++independent;
        }
        if (!foundMoved || independent != boxes.size())
            return stale();

        const auto tree = displaygeometry::placementTree(boxes, root);
        if (!tree)
            return stale();
        std::vector<Placement> placements;
        for (const auto& edge : *tree)
            placements.push_back({ids[edge.display], ids[edge.parent], uint32_t(edge.side), edge.offset});

        // Keep modes, mirror groups and the primary as they are on the
        // service's current revision, rather than editing a second draft.
        OutputModel current;
        current.setState(state);
        m_layoutError.clear();
        if (!m_screen.client().apply(current.requests(), primary, placements, current.mirrorGroups(), true))
            m_layoutError = tr("Could not apply the display arrangement.");
        updateScreens();
    }

    void buildModes()
    {
        Card* card = m_screenPage->addChild<Card>(Card::Style::List);
        m_brightnessRow = card->addChild<HalfRow>(tr("Brightness"));
        m_brightnessRow->setName("display:brightness");
        m_brightnessRow->setInteractive(false);
        m_brightnessRow->setMinimumRowHeight(metrics::controlRowHeight);
        m_brightnessSlider = m_brightnessRow->addContent<RowSlider>();
        m_brightnessRow->setControl(m_brightnessSlider);
        Slider* slider = m_brightnessSlider->slider();
        slider->setRange(1, 100);
        slider->setStepSize(1);
        slider->onMoved = [this](double value) {
            if (m_brightness.edit(int(std::lround(value))))
                m_brightnessTimer.start();
        };
        slider->setValueToolTip([](double value) { return std::to_string(std::lround(value)); });

        m_resolution = card->addChild<ComboRow>(tr("Resolution"))->control();
        m_resolution->setName("display:resolution");
        m_resolution->onActivated = [this](int index) { outputs().setResolutionIndex(currentRow(), index); };

        m_refreshRate = card->addChild<ComboRow>(tr("Refresh rate"))->control();
        m_refreshRate->setName("display:refresh");
        m_refreshRate->onActivated = [this](int index) { outputs().setRefreshRateIndex(currentRow(), index); };

        m_scale = card->addChild<ComboRow>(tr("Scale"))->control();
        m_scale->setName("display:scale");
        m_scale->onActivated = [this](int index) {
            const std::vector<double> scales = outputs().supportedScales();
            if (index >= 0 && index < int(scales.size()))
                outputs().setScale(currentRow(), scales[index]);
        };

        // Paired with the labels as the old rotation pictures were.
        m_rotation = card->addChild<ComboRow>(tr("Rotation"))->control();
        m_rotation->setItems(std::vector<std::string>{trc("rotation", "Normal"), "90°", "180°", "270°"});
        m_rotation->setName("display:rotation");
        m_rotation->onActivated = [this](int index) {
            static const int rotations[] = {OutputModel::None, OutputModel::Left, OutputModel::Inverted,
                                            OutputModel::Right};
            if (index >= 0 && index < 4)
                outputs().setRotation(currentRow(), rotations[index]);
        };
    }

    // How a screen sits among the others.
    void buildArrangement()
    {
        m_arrangement = m_screenPage->addChild<Card>(Card::Style::List);
        m_arrangement->setName("display:arrangement");
        m_enabled = m_arrangement->addChild<SwitchRow>(tr("Enabled"));
        m_enabled->onToggled = [this](bool checked) {
            if (!outputs().setEnabled(currentRow(), checked))
                updateScreens();
        };
        // A screen stops being primary only when another one takes over, so
        // the switch turns on and never off.
        m_primary = m_arrangement->addChild<SwitchRow>(tr("Primary"));
        m_primary->onToggled = [this](bool) {
            if (!outputs().setPrimary(currentRow()))
                updateScreens();
        };
        m_modeRow = m_arrangement->addChild<ComboRow>(tr("Mode"));
        m_mode = m_modeRow->control();
        m_mode->onActivated = [this](int index) { outputs().setReplicationSourceIndex(currentRow(), index); };

        HalfRow* positionRow = m_arrangement->addChild<HalfRow>(tr("Position"));
        positionRow->setInteractive(false);
        positionRow->setMinimumRowHeight(metrics::controlRowHeight);
        RowLayout* fields = positionRow->addContent<RowLayout>();
        positionRow->setControl(fields);
        fields->setSpacing(metrics::controlSpacing);
        m_positionX = fields->addChild<NumberField>();
        m_positionY = fields->addChild<NumberField>();
        // Equal halves, as Layout.preferredWidth 1 on both gives.
        m_positionX->setLayoutHints({.fillWidth = true, .preferredWidth = 1});
        m_positionY->setLayoutHints({.fillWidth = true, .preferredWidth = 1});
        m_positionX->onEditingFinished = [this](int x) {
            outputs().setPosition(currentRow(), {x, outputs().position(currentRow()).y});
        };
        m_positionY->onEditingFinished = [this](int y) {
            outputs().setPosition(currentRow(), {outputs().position(currentRow()).x, y});
        };
    }

    void buildNightLight()
    {
        auto* host = m_colorPanel->nightLightHost();
        m_nightCard = host->addChild<Card>(Card::Style::List);
        m_nightCard->setName("display:nightlight");
        m_nightOpen = m_nightCard->addChild<NavigationItem>(tr("Night Light"));
        m_nightOpen->setName("display:nightlight-open");
        m_nightOpen->onClicked = [this] { openNightLight(); };
    }

    void finishNightLightEdit()
    {
        // Closing (including Escape or a lost service) must not leave a tint
        // preview running. Flush a final temperature only while still valid.
        if (m_temperatureTimer.isActive()) {
            m_temperatureTimer.stop();
            if (m_nightLight.loaded() && m_nightLight.available())
                m_nightLight.setTemperature(m_pendingTemperature);
        }
        m_nightLight.setPreview(false);
    }

    void openNightLight()
    {
        if (!m_nightLight.loaded() || !m_nightLight.available()
            || (m_nightDialog && m_nightDialog->isOpen()))
            return;
        m_nightDialog = std::make_unique<FormDialog>(settingsWindow(), tr("Night Light"), 440);
        auto* controls = m_nightDialog->content()->addChild<Card>(Card::Style::List);
        m_nightSwitch = controls->addChild<SwitchRow>(tr("Night Light"));
        m_nightSwitch->setName("display:nightlight-switch");
        m_nightSwitch->onToggled = [this](bool checked) { m_nightLight.setEnabled(checked); };

        m_temperature = controls->addChild<SliderRow>(tr("Color temperature"));
        m_temperature->setName("display:nightlight-temperature");
        m_temperature->setCaptions(tr("Less warm"), tr("More warm"));
        m_temperature->setRange(0, 1);
        m_temperature->onMoved = [this](double value) {
            if (m_nightDialog && m_nightDialog->isOpen() && m_nightLight.available()) {
                m_pendingTemperature = value;
                m_temperatureTimer.start();
            }
        };
        m_temperature->onPressedChanged = [this] {
            if (!m_nightDialog || !m_nightDialog->isOpen() || !m_nightLight.available())
                return;
            const bool pressed = m_temperature->isPressed();
            // The last move goes out before the preview ends, or it would only be saved.
            if (!pressed && m_temperatureTimer.isActive()) {
                m_temperatureTimer.stop();
                m_nightLight.setTemperature(m_pendingTemperature);
            }
            m_nightLight.setPreview(pressed);
        };

        m_schedule = controls->addChild<ComboRow>(tr("Schedule"))->control();
        m_schedule->setItems(std::vector<std::string>{tr("Never"), tr("Sunset to sunrise"), tr("Custom")});
        m_schedule->setName("display:schedule");
        m_schedule->onActivated = [this](int index) { m_nightLight.setSchedule(index); };

        m_sunsetRow = controls->addChild<ListRow>(tr("Sunset"));
        m_sunsetRow->setName("display:sunset");
        m_sunsetRow->setInteractive(false);
        m_sunset = m_sunsetRow->addContent<SecondaryLabel>();
        m_sunriseRow = controls->addChild<ListRow>(tr("Sunrise"));
        m_sunriseRow->setInteractive(false);
        m_sunrise = m_sunriseRow->addContent<SecondaryLabel>();

        m_fromRow = controls->addChild<ListRow>(tr("From"));
        m_fromRow->setName("display:from");
        m_fromRow->setInteractive(false);
        m_from = m_fromRow->addContent<TimeComboBox>();
        m_from->onPicked = [this](int minutes) { m_nightLight.setCustomStart(minutes); };
        m_toRow = controls->addChild<ListRow>(tr("To"));
        m_toRow->setInteractive(false);
        m_to = m_toRow->addContent<TimeComboBox>();
        m_to->onPicked = [this](int minutes) { m_nightLight.setCustomEnd(minutes); };
        m_nightDialog->content()->addChild<Footnote>(
            tr("Night Light follows one schedule for the whole session."));
        auto* done = m_nightDialog->addButtonRow()->addChild<DialogButton>(tr("Done"), true);
        done->setName("display:nightlight-done");
        done->onClicked = [this] { m_nightDialog->requestClose(); };
        m_nightDialog->onClosed = [this] { finishNightLightEdit(); };
        updateNightLight();
        m_nightDialog->show();
    }

    void updateScreens()
    {
        OutputModel& model = outputs();
        const int count = model.count();
        std::vector<std::string> names;
        for (int row = 0; row < count; ++row) {
            const auto name = model.name(row).empty() ? tr("Screen") : model.name(row);
            names.push_back(count > 1 ? std::to_string(row + 1) + " · " + name : name);
        }
        if (names != m_tabNames) {
            m_tabNames = names;
            const int current = m_screenTabs->currentIndex();
            m_screenTabs->setItems(names);
            m_screenTabs->setCurrentIndex(std::min(std::max(current, 0), std::max(count - 1, 0)));
        }
        m_screens->setVisible(count > 0);
        m_screenName->setVisible(count == 1);
        m_screenTabs->setVisible(count > 1);
        const int row = currentRow();
        const auto &colorState = m_screen.client().state();
        m_colorPanel->selectOutput(row>=0 && row<count ? model.id(row) : std::string(),colorState.instanceId,
                                   colorState.topologyGeneration,colorState.appliedRevision,m_screen.client().available());
        m_screenName->setText(count > 0 && !model.name(row).empty() ? model.name(row) : tr("Screen"));
        if (m_screen.busy())
            m_layoutError.clear();
        m_screenPage->setEnabled(m_screen.available() && !m_screen.busy() && !m_screen.pendingConfirmation()
                                 && m_screen.client().state().previewToken.empty());

        m_colorPanel->setOutputControlsEnabled(m_screenPage->isEnabled());
        m_mapCard->setEnabled(m_screenPage->isEnabled() && m_screen.client().available());
        m_mapCard->setVisible(m_map->refresh(model, row));

        if (count > 0) {
            const std::vector<std::string> resolutions = model.resolutions(row);
            std::vector<std::string> resolutionItems;
            for (int i = 0; i < int(resolutions.size()); ++i) {
                // "Recommended" is only a hint while choosing.
                resolutionItems.push_back(i == model.recommendedResolutionIndex(row) ? recommended(resolutions[i])
                                                                                     : resolutions[i]);
            }
            setItems(m_resolution, resolutionItems);
            m_resolution->setCurrentIndex(model.resolutionIndex(row));
            const int resolution = m_resolution->currentIndex();
            m_resolution->setDisplayText(resolution >= 0 && resolution < int(resolutions.size())
                                             ? resolutions[resolution]
                                             : std::string());

            setItems(m_refreshRate, model.refreshRates(row));
            m_refreshRate->setCurrentIndex(std::max(0, model.refreshRateIndex(row)));

            const std::vector<double> scales = model.supportedScales();
            std::vector<std::string> scaleItems;
            int nearest = 0;
            for (int i = 0; i < int(scales.size()); ++i) {
                const bool recommendedScale = std::abs(scales[i] - model.recommendedScale(row)) < 0.001;
                scaleItems.push_back(recommendedScale ? recommended(percent(scales[i])) : percent(scales[i]));
                // The nearest step, for a scale set some other way.
                if (std::abs(scales[i] - model.scale(row)) < std::abs(scales[nearest] - model.scale(row)))
                    nearest = i;
            }
            setItems(m_scale, scaleItems);
            m_scale->setCurrentIndex(nearest);
            m_scale->setDisplayText(percent(scales[nearest]));

            static const int rotations[] = {OutputModel::None, OutputModel::Left, OutputModel::Inverted,
                                            OutputModel::Right};
            const auto rotation = std::find(std::begin(rotations), std::end(rotations), model.rotation(row));
            m_rotation->setCurrentIndex(rotation == std::end(rotations) ? 0 : int(rotation - std::begin(rotations)));

            m_arrangement->setVisible(count > 1);
            m_enabled->setChecked(model.isEnabled(row));
            m_primary->setChecked(model.isPrimary(row));
            m_primary->control()->setEnabled(model.isEnabled(row) && !model.isPrimary(row));
            m_modeRow->setVisible((model.capabilities(row) & 4) != 0);
            setItems(m_mode, model.replicationSources(row));
            m_mode->setCurrentIndex(model.replicationSourceIndex(row));
            // Typing keeps its text until it is applied; a position changed elsewhere still shows.
            if (!m_positionX->hasFocus())
                m_positionX->setText(std::to_string(model.position(row).x));
            if (!m_positionY->hasFocus())
                m_positionY->setText(std::to_string(model.position(row).y));
        }
        m_brightness.setDisplay(m_screen.available() && row >= 0 && row < count ? model.drmConnector(row) : std::string());
        updateBrightness();

        const auto error = m_layoutError.empty() ? m_screen.error() : m_layoutError;
        m_errorCard->setVisible(m_screen.loaded() && (!m_screen.available() || !error.empty()));
        m_error->setText(m_screen.available() ? error : tr("Display configuration is unavailable in this session."));
        updateConfirmation();
    }

    void updateBrightness()
    {
        if (!m_brightness.pending())
            m_brightnessTimer.stop();
        m_brightnessRow->setVisible(m_brightness.available());
        if (!m_brightnessSlider->slider()->isPressed() && !m_brightness.pending())
            m_brightnessSlider->slider()->setValue(m_brightness.value());
    }

    // Only when they change, so an open menu stays as it is.
    void setItems(RowComboBox* box, const std::vector<std::string>& items)
    {
        std::vector<std::string>& shown = m_items[box];
        if (shown == items)
            return;
        shown = items;
        box->setItems(items);
    }

    // The compositor reverts the previewed mode on its own deadline; the
    // dialog only relays it and goes away with the preview.
    void updateConfirmation()
    {
        if (!m_screen.pendingConfirmation()) {
            m_confirmation.reset();
            return;
        }
        const int seconds = m_screen.confirmationSeconds();
        std::string text = trn("The previous settings come back in {n} second.",
                                     "The previous settings come back in {n} seconds.", seconds);
        if (!m_screen.error().empty())
            text = m_screen.error() + "\n" + text;
        if (m_confirmation && m_confirmation->window()) {
            m_confirmation->setText(text);
            return;
        }
        // A color confirmation has a tracked persistence result. While that
        // operation is running, do not recreate a window just closed by Keep.
        if (m_screen.busy() || (m_confirmation && !m_screen.client().ownsResultPreview()))
            return;
        m_confirmation = std::make_unique<ConfirmDialog>(&settingsWindow().window(),
                                                         tr("Keep these display settings?"), text);
        m_confirmation->setCancelText(tr("Revert"));
        m_confirmation->setConfirmText(tr("Keep"));
        m_confirmation->onAccepted = [this] { m_screen.keep(); };
        m_confirmation->onRejected = [this] { m_screen.revert(); };
        m_confirmation->show();
    }

    void updateNightLight()
    {
        m_colorPanel->setNightLightAvailable(m_nightLight.available());
        m_nightCard->setVisible(m_nightLight.available());
        m_nightCard->setEnabled(m_nightLight.loaded());
        const bool scheduled = m_nightLight.schedule() == NightLight::SunsetToSunrise
                               || m_nightLight.schedule() == NightLight::Custom;
        m_nightOpen->setValue(!m_nightLight.loaded() ? "" : m_nightLight.enabled() ? tr("Enabled")
                              : scheduled ? tr("Scheduled") : tr("Disabled"));
        if (!m_nightDialog || !m_nightDialog->isOpen())
            return;
        if (!m_nightLight.loaded() || !m_nightLight.available()) {
            m_nightDialog->requestClose();
            return;
        }
        m_nightSwitch->setChecked(m_nightLight.enabled());
        m_temperature->setValue(m_nightLight.temperature());
        m_schedule->setCurrentIndex(m_nightLight.schedule());
        const bool sunsetToSunrise = m_nightLight.schedule() == NightLight::SunsetToSunrise;
        const bool custom = m_nightLight.schedule() == NightLight::Custom;
        m_sunsetRow->setVisible(sunsetToSunrise);
        m_sunriseRow->setVisible(sunsetToSunrise);
        m_sunset->setText(timeOfDay(m_nightLight.sunset()));
        m_sunrise->setText(timeOfDay(m_nightLight.sunrise()));
        m_fromRow->setVisible(custom);
        m_toRow->setVisible(custom);
        m_from->setMinutes(m_nightLight.customStart());
        m_to->setMinutes(m_nightLight.customEnd());
    }

    Screen m_screen;
    std::string m_layoutError;
    NightLight m_nightLight;
    Brightness m_brightness;
    base::Timer m_brightnessTimer;
    base::Timer m_temperatureTimer;
    double m_pendingTemperature = 0;
    std::vector<std::string> m_tabNames;
    ColumnLayout* m_screens;
    Card* m_mapCard;
    DisplayMap* m_map;
    SectionLabel* m_screenName;
    SegmentedControl* m_screenTabs;
    ColumnLayout* m_screenPage;
    HalfRow* m_brightnessRow;
    RowSlider* m_brightnessSlider;
    RowComboBox* m_resolution;
    RowComboBox* m_refreshRate;
    RowComboBox* m_scale;
    RowComboBox* m_rotation;
    OutputColorPanel* m_colorPanel;
    Card* m_arrangement;
    SwitchRow* m_enabled;
    SwitchRow* m_primary;
    ComboRow* m_modeRow;
    RowComboBox* m_mode;
    NumberField* m_positionX;
    NumberField* m_positionY;
    Card* m_errorCard;
    Label* m_error;
    Card* m_nightCard;
    NavigationItem* m_nightOpen;
    std::unique_ptr<FormDialog> m_nightDialog;
    SwitchRow* m_nightSwitch;
    SliderRow* m_temperature;
    RowComboBox* m_schedule;
    ListRow* m_sunsetRow;
    Label* m_sunset;
    ListRow* m_sunriseRow;
    Label* m_sunrise;
    ListRow* m_fromRow;
    TimeComboBox* m_from;
    ListRow* m_toRow;
    TimeComboBox* m_to;
    std::unique_ptr<ConfirmDialog> m_confirmation;
    std::map<RowComboBox*, std::vector<std::string>> m_items;
    std::vector<base::Subscription> m_subscriptions;
};

} // namespace

static const PageRegistration registration("display", [](SettingsWindow& window) -> std::unique_ptr<Page> {
    return std::make_unique<DisplayPage>(window);
});

} // namespace settings
