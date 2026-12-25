// SPDX-License-Identifier: BSD-3-Clause
#include "colorpanel.h"
#include <algorithm>
#include <charconv>
#include <cmath>
#include "base/i18n.h"
#include "cutefish/display/icc_file.h"
#include "ui/file_chooser.h"
#include "ui/slider.h"
#include "widgets/sliderrow.h"
#include "ui/label.h"
#include "ui/text_field.h"
#include "widgets/listrow.h"
#include "widgets/standardbutton.h"
using namespace cutefish;
using namespace cutefish::ui;
using cutefish::i18n::format;
using cutefish::i18n::tr;
namespace settings {
namespace {
std::string gainText(int gain)
{
    auto value = std::to_string(gain / 10);
    if (gain % 10)
        value += "." + std::to_string(gain % 10);
    return format(tr("{n}%"), {{"n", value}});
}
}
OutputColorPanel::OutputColorPanel(cutefish::display::DisplayClient* client, Window* dialogParent)
    : m_client(client), m_dialogParent(dialogParent), m_service(base::dbus::Connection::session(), "org.cutefish.DisplayConfig",
          "/org/cutefish/DisplayConfig1", "org.cutefish.DisplayConfig1")
{
    setName("display:output-color");
    m_hdr = addChild<SwitchRow>(tr("High dynamic range (HDR)"));
    m_hdr->setName("display:hdr-switch");
    m_status = addChild<Label>();
    m_status->setName("display:hdr-status");
    m_status->setWrap(true);
    m_status->setLayoutHints({ .fillWidth = true });
    m_reason = addChild<Label>();
    m_reason->setName("display:hdr-reason");
    m_reason->setWrap(true);
    m_reason->setLayoutHints({ .fillWidth = true });
    m_encoding = addChild<InfoRow>(tr("Output encoding"));
    m_configuredTransport = addChild<InfoRow>(tr("Configured output transport"));
    m_configuredTransport->setName("display:configured-transport");
    m_bits = addChild<InfoRow>(tr("Scanout depth"));
    m_peak = addChild<InfoRow>(tr("HDR target peak luminance"));
    m_effectiveWhite = addChild<InfoRow>(tr("Effective SDR reference white"));
    m_headroom = addChild<InfoRow>(tr("HDR target headroom"));
    m_headroom->setName("display:hdr-headroom");
    m_icc = addChild<InfoRow>(tr("SDR display profile"));
    m_icc->setName("display:sdr-icc");
    m_chooseIcc = addChild<StandardButton>(tr("Choose SDR display profile…"));
    m_chooseIcc->setName("display:icc-choose");
    m_clearIcc = addChild<StandardButton>(tr("Remove SDR display profile"));
    m_clearIcc->setName("display:icc-clear");
    m_chooseIcc->onClicked = [this] { chooseProfile(); };
    m_clearIcc->onClicked = [this] { clearProfile(); };
    m_whiteRow = addChild<TextFieldRow>(tr("SDR reference white (cd/m²)"), 80);
    m_white = m_whiteRow->field();
    m_white->setMaximumLength(3);
    m_white->setName("display:hdr-white");
    m_try = addChild<StandardButton>(tr("Preview reference white"));
    m_try->setName("display:hdr-preview-white");
    m_reset = addChild<StandardButton>(tr("Reset HDR settings"));
    m_reset->setName("display:hdr-reset");
    m_dimRequested = addChild<InfoRow>(tr("Requested rendering gain"));
    m_dimRequested->setName("display:dim-requested");
    m_dimApplied = addChild<InfoRow>(tr("Applied rendering gain"));
    m_dimApplied->setName("display:dim-effective");
    m_dimSaved = addChild<InfoRow>(tr("Saved rendering gain"));
    m_dimSaved->setName("display:dim-saved");
    m_dimSlider = addChild<SliderRow>(tr("Software dimming"));
    m_dimSlider->setName("display:dim-slider");
    m_dimSlider->setRange(100, 1000);
    m_dimSlider->setStepSize(1);
    m_dimSlider->setCaptions(gainText(100), gainText(1000));
    m_dimSlider->slider()->setValueToolTip([](double value) { return gainText(int(std::lround(value))); });
    m_dimPreview = addChild<StandardButton>(tr("Preview software dimming"));
    m_dimPreview->setName("display:dim-preview");
    m_dimSlider->onMoved = [this](double value) {
        if (!canEditDim())
            return;
        m_dimDraft = std::clamp(int(std::lround(value)), 100, 1000);
        // Local draft only. No D-Bus calls while dragging or using arrow keys.
        m_dimSlider->setValue(m_dimDraft);
        m_dimPreview->setEnabled(m_dimDraft != m_softwareLuminance->requestedPermille);
    };
    m_dimPreview->onClicked = [this] { previewDim(); };
    m_dimHelp = addChild<Label>(tr("Software dimming changes rendered light, not the physical backlight. 100% is neutral."));
    m_dimHelp->setWrap(true);
    m_dimHelp->setLayoutHints({.fillWidth = true});
    m_dimReason = addChild<Label>();
    m_dimReason->setWrap(true);
    m_dimReason->setLayoutHints({.fillWidth = true});
    m_hdr->onToggled = [this](bool enabled) {
        if (m_state)
            preview(enabled, m_state->white);
    };
    m_try->onClicked = [this] {
        if (!m_state)
            return;
        int v = 0;
        const auto &s = m_white->text();
        auto [end, ec] = std::from_chars(s.data(), s.data() + s.size(), v);
        if (ec != std::errc() || end != s.data() + s.size() || v < 80 || v > 400) {
            m_error = tr("Enter a reference white from 80 to 400 cd/m².");
            render();
            return;
        }
        preview(m_state->requested, v);
    };
    m_reset->onClicked = [this] { preview(false, 203); };
    if (m_client)
        m_finished = m_client->operationFinished.connect([this](const auto& result) {
            if (m_waiting)
                complete(result.succeeded && !result.degraded, result.message);
        });
    m_colorChanged = m_service.onSignal("OutputColorChanged", [this](const auto &) { refresh(); });
    setVisible(false);
}
OutputColorPanel::~OutputColorPanel() = default;

void OutputColorPanel::selectOutput(
    std::string id, std::string instance, uint64_t generation, uint64_t revision, bool available)
{
    if (!available)
        id.clear();
    if (id == m_selected && instance == m_instance && generation == m_generation
        && revision == m_revision)
        return;
    const bool newOwner = instance != m_instance || !available;
    const bool changed = id != m_selected || newOwner;
    if (changed) {
        ++m_selectionEpoch;
        m_chooser.reset();
        m_waiting = false;
    }
    m_selected = std::move(id);
    m_instance = std::move(instance);
    m_generation = generation;
    m_revision = revision;
    m_read = {};
    ++m_query;
    if (changed) {
        m_error.clear();
        m_state.reset();
        m_presentation.reset();
        m_softwareLuminance.reset();
        m_dimDraft = 1000;
        setVisible(false);
    }
    if (!m_selected.empty())
        refresh();
}
void OutputColorPanel::refresh()
{
    if (m_selected.empty())
        return;
    const auto serial = ++m_query;
    m_read = m_service.callAsync("GetOutputColorState", [this, serial](const base::dbus::Reply &r) {
        if (m_query != serial)
            return;
        auto snapshot = cutefish::display::readOutputColorSnapshot(r.value<std::string>().value_or(""), m_selected);
        if (snapshot
            && (snapshot->color.instance != m_instance || snapshot->color.generation != m_generation
                || snapshot->color.revision != m_revision))
            snapshot.reset(); // A newer topology signal will refresh the correct output.
        presentSnapshot(std::move(snapshot));
    });
}

void OutputColorPanel::present(std::optional<cutefish::display::OutputColorState> state)
{
    // Existing headless tests inject the legacy format.
    if (state)
        presentSnapshot(cutefish::display::OutputColorSnapshot{std::move(*state), {}, {}});
    else
        presentSnapshot(std::nullopt);
}

void OutputColorPanel::presentSnapshot(std::optional<cutefish::display::OutputColorSnapshot> snapshot)
{
    using namespace cutefish::display;
    std::optional<OutputColorState> state;
    if (snapshot)
        state = std::move(snapshot->color);
    const bool changedRevision = state && (!m_state || state->id != m_state->id
        || state->instance != m_state->instance || state->generation != m_state->generation
        || state->revision != m_state->revision);
    const bool updateWhite = state
        && (!m_state || state->id != m_state->id || state->white != m_state->white
            || !m_white->hasFocus());
    auto dim = snapshot ? std::move(snapshot->softwareLuminance) : std::nullopt;
    if (dim && (changedRevision || !m_softwareLuminance
                || m_softwareLuminance->requestedPermille != dim->requestedPermille
                || m_softwareLuminance->selectable != dim->selectable)) {
        m_dimDraft = dim->requestedPermille;
        // A tab/revision change replaces a draft immediately, not after the
        // previous slider gesture's normal settling timer.
        m_dimSlider->setValue(m_dimDraft);
        m_dimSlider->slider()->setValue(m_dimDraft);
    }
    m_softwareLuminance = std::move(dim);
    m_presentation = snapshot ? std::move(snapshot->presentation) : std::nullopt;
    m_state = std::move(state);
    setVisible(m_state.has_value());
    if (updateWhite)
        m_white->setText(std::to_string(m_state->white));
    render();
}

bool OutputColorPanel::canEditTransport() const
{
    return m_state && (!m_presentation || m_presentation->pixelsPresented());
}

bool OutputColorPanel::canEditDim() const
{
    return canEditTransport() && !m_waiting && m_softwareLuminance
           && m_softwareLuminance->selectable && m_softwareLuminance->effectivePermille.has_value();
}

void OutputColorPanel::render()
{
    if (!m_state)
        return;
    const auto &s = *m_state;
    using cutefish::display::OutputPresentationRoute;
    const bool routeAvailable = canEditTransport();
    const bool sdrPresented = m_presentation ? m_presentation->route == OutputPresentationRoute::Sdr : !s.active;
    const bool hdrPresented = s.active && (!m_presentation || m_presentation->route == OutputPresentationRoute::HdrPq);
    // Switch shows the requested state; the separate status describes real presentation.
    m_hdr->setChecked(s.requested);
    m_hdr->setVisible(s.supported || s.requested);
    const bool blocked = s.status == "off" && !s.reason.empty();
    m_hdr->setEnabled(routeAvailable && !m_waiting && ((s.supported && !blocked) || s.requested));
    std::string status = hdrPresented       ? tr("HDR is active.")
            : s.requested            ? tr("HDR requested; SDR output is active.")
            : s.status == "reverted" ? tr("HDR change reverted; SDR output is active.")
            : s.status == "failed"   ? tr("HDR could not be activated.")
            : !s.supported           ? tr("HDR is not available on this output.")
            : !s.reason.empty()      ? tr("HDR is unavailable in the current configuration.")
                                     : tr("HDR supported; SDR output is active.");
    if (m_presentation) {
        switch (m_presentation->route) {
        case OutputPresentationRoute::Blanked:
            status = s.requested ? tr("HDR requested; the display is blanked.") : tr("The display is blanked.");
            break;
        case OutputPresentationRoute::None:
            status = s.requested ? tr("HDR requested; no active display presentation.") : tr("No active display presentation.");
            break;
        case OutputPresentationRoute::Unknown:
            status = s.requested ? tr("HDR requested; display presentation is unconfirmed.")
                                 : tr("Display presentation is unconfirmed.");
            break;
        default: break;
        }
    }
    m_status->setText(status);
    m_reason->setText(!m_error.empty() ? tr(m_error.c_str()) : s.reason.empty() ? "" : tr(s.reason.c_str()));
    m_reason->setVisible(!m_reason->text().empty());
    std::string encoding = s.encoding;
    std::string configured;
    if (m_presentation) {
        const auto& transport = m_presentation->configuredHdrTransport;
        configured = !transport ? tr("Not reported") : *transport ? tr("HDR (PQ)") : tr("SDR");
        switch (m_presentation->route) {
        case OutputPresentationRoute::Blanked: encoding = tr("Blanked"); break;
        case OutputPresentationRoute::None: encoding = tr("No presentation"); break;
        case OutputPresentationRoute::Unknown: encoding = tr("Unknown"); break;
        default: break;
        }
    }
    m_configuredTransport->setValue(configured);
    m_encoding->setValue(encoding);
    m_bits->setValue((!m_presentation || hdrPresented) && s.scanoutBits > 0
            ? format(tr("{n} bits per channel"), { { "n", std::to_string(s.scanoutBits) } })
            : tr("Not reported"));
    m_peak->setValue(s.peak > 0 ? std::to_string(s.peak) + " cd/m²" : "");
    m_peak->setVisible(s.peak > 0);
    m_effectiveWhite->setValue(
        hdrPresented && s.effectiveWhite > 0 ? std::to_string(s.effectiveWhite) + " cd/m²" : "");
    m_effectiveWhite->setVisible(hdrPresented && s.effectiveWhite > 0);
    // This describes the configured HDR rendering target, not the physical panel.
    std::string headroom;
    if (hdrPresented && s.targetHeadroom) {
        char digits[48];
        const auto [end, ec] = std::to_chars(digits, digits + sizeof(digits), *s.targetHeadroom,
                                             std::chars_format::fixed, 2);
        if (ec == std::errc{})
            headroom = std::string(digits, end) + "×";
    }
    m_headroom->setValue(headroom);
    // ICC assignment is an explicit profile preview, separate from rendering
    // gain. Show confirmed/pending state without asserting a dark route is SDR.
    std::string profile;
    if (s.sdrIcc && s.sdrIcc->previewing) {
        profile = !sdrPresented || !s.sdrIcc->previewPresented ? tr("Waiting for SDR profile preview")
                : s.sdrIcc->active ? tr("SDR profile preview is active")
                                   : tr("Unprofiled SDR preview is active");
    } else if (s.sdrIcc && s.sdrIcc->configured) {
        const bool active = sdrPresented && s.sdrIcc->active;
        profile = active ? tr("Active") : tr("Configured, not active");
        if (!active && (!m_presentation || m_presentation->pixelsPresented()) && !s.sdrIcc->status.empty())
            profile += ": " + s.sdrIcc->status;
    }
    if (profile.empty() && sdrPresented && s.iccSelectable)
        profile = tr("Not configured");
    m_icc->setValue(profile);
    const bool iccSelectable = sdrPresented && s.iccSelectable;
    m_chooseIcc->setVisible(iccSelectable);
    m_chooseIcc->setEnabled(iccSelectable && !m_waiting);
    m_clearIcc->setVisible(iccSelectable && s.sdrIcc && s.sdrIcc->configured);
    m_clearIcc->setEnabled(iccSelectable && !m_waiting);
    m_whiteRow->setVisible(s.supported);
    m_try->setVisible(s.supported);
    m_reset->setVisible(s.supported || s.requested || s.white != 203);
    m_white->setEnabled(routeAvailable && s.supported && !m_waiting);
    m_try->setEnabled(routeAvailable && s.supported && !m_waiting);
    m_reset->setEnabled(routeAvailable && !m_waiting && (s.requested || s.white != 203));

    const auto& dim = m_softwareLuminance;
    const bool showDim = dim && (dim->selectable || dim->effectivePermille
                                 || dim->requestedPermille != 1000 || dim->confirmedPermille != 1000);
    m_dimRequested->setValue(showDim && dim->requestedPermille != dim->confirmedPermille
                                ? gainText(dim->requestedPermille) : "");
    m_dimApplied->setValue(showDim ? (routeAvailable && dim->effectivePermille
                                    ? gainText(*dim->effectivePermille) : tr("Not reported")) : "");
    m_dimSaved->setValue(showDim ? gainText(dim->confirmedPermille) : "");
    const bool dimEditor = routeAvailable && dim && dim->selectable && dim->effectivePermille;
    m_dimSlider->setVisible(dimEditor);
    m_dimSlider->setSliderEnabled(canEditDim());
    m_dimPreview->setVisible(dimEditor);
    m_dimPreview->setEnabled(canEditDim() && m_dimDraft != dim->requestedPermille);
    m_dimHelp->setVisible(dimEditor);
    m_dimReason->setText(showDim && !dimEditor ? tr(dim->reason.c_str()) : "");
    m_dimReason->setVisible(!m_dimReason->text().empty());
}
void OutputColorPanel::preview(bool hdr, int white)
{
    if (!canEditTransport() || m_waiting)
        return;
    m_error.clear();
    m_waiting = true;
    render();
    submitPreview(*m_state, hdr, white);
}

void OutputColorPanel::submitPreview(const cutefish::display::OutputColorState &s, bool hdr, int white)
{
    if (!m_client || !m_client->previewOutputColor(s, hdr, white))
        complete(false, tr("Display configuration changed. Try again."));
}

bool OutputColorPanel::matchesIccSelection(const cutefish::display::OutputColorState& expected) const
{
    return expected.iccSelectable && m_state && m_state->iccSelectable && !m_state->active && !m_waiting
           && (!m_presentation || m_presentation->route == cutefish::display::OutputPresentationRoute::Sdr)
           && expected.instance == m_state->instance && expected.generation == m_state->generation
           && expected.revision == m_state->revision && expected.id == m_state->id;
}

void OutputColorPanel::chooseProfile()
{
    if (!m_state || !matchesIccSelection(*m_state) || (m_chooser && m_chooser->isOpen()))
        return;
    const auto expected = *m_state;
    const auto selectionEpoch = m_selectionEpoch;
    m_chooser = std::make_unique<FileChooser>(m_dialogParent);
    m_chooser->setTitle(tr("Choose SDR display profile"));
    m_chooser->setMode(FileChooser::Mode::OpenFile);
    m_chooser->setFilters({{tr("ICC display profiles"), {"*.icc", "*.icm", "*.ICC", "*.ICM"}, {}}});
    m_chooser->onAccepted = [this, expected, selectionEpoch](const std::vector<std::string>& paths, const std::string&) {
        if (selectionEpoch == m_selectionEpoch && paths.size() == 1)
            previewIccFile(expected, paths.front());
    };
    m_chooser->open();
}

void OutputColorPanel::previewIccFile(const cutefish::display::OutputColorState& expected, const std::string& path)
{
    if (!matchesIccSelection(expected)) {
        m_error = tr("Display configuration changed. Try again.");
        render();
        return;
    }
    // Do not transmit the path (or copy the profile into preferences here).
    // The compositor alone validates, previews and persists accepted bytes.
    const auto fd = cutefish::display::openIccProfile(path);
    if (!fd.isValid()) {
        m_error = tr("Choose a readable ICC profile no larger than 4 MiB.");
        render();
        return;
    }
    m_error.clear();
    m_waiting = true;
    render();
    submitIccPreview(expected, fd);
}

void OutputColorPanel::clearProfile()
{
    if (!m_state || !matchesIccSelection(*m_state) || !m_state->sdrIcc || !m_state->sdrIcc->configured)
        return;
    m_error.clear();
    m_waiting = true;
    render();
    submitClearIcc(*m_state);
}

void OutputColorPanel::submitIccPreview(const cutefish::display::OutputColorState &s, const base::dbus::UnixFd& fd)
{
    if (!m_client || !m_client->previewOutputIcc(s, fd))
        complete(false, tr("Display configuration changed. Try again."));
}

void OutputColorPanel::submitClearIcc(const cutefish::display::OutputColorState &s)
{
    if (!m_client || !m_client->previewClearOutputIcc(s))
        complete(false, tr("Display configuration changed. Try again."));
}

void OutputColorPanel::previewDim()
{
    if (!canEditDim() || m_dimDraft == m_softwareLuminance->requestedPermille)
        return;
    const cutefish::display::OutputColorSnapshot snapshot{*m_state, m_presentation, m_softwareLuminance};
    m_error.clear();
    m_waiting = true;
    render();
    submitDimPreview(snapshot, m_dimDraft);
}

void OutputColorPanel::submitDimPreview(const cutefish::display::OutputColorSnapshot &snapshot, int gainPermille)
{
    if (!m_client || !m_client->previewOutputSoftwareLuminance(snapshot, gainPermille))
        complete(false, tr("Display configuration changed. Try again."));
}

void OutputColorPanel::complete(bool success, const std::string &error)
{
    m_waiting = false;
    m_error = success ? "" : error.empty() ? tr("The display rejected the color change.") : error;
    render();
    refresh();
}
}
