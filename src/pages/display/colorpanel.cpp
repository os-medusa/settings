// SPDX-License-Identifier: BSD-3-Clause
#include "colorpanel.h"
#include "hdrsample.h"
#include "hdrcomparison.h"
#include "hdrinline.h"
#include "ui/dialog_window.h"
#include <algorithm>
#include <charconv>
#include <chrono>
#include <cmath>
#include <utility>
#include "base/i18n.h"
#include "cutefish/display/icc_file.h"
#include "ui/file_chooser.h"
#include "ui/slider.h"
#include "widgets/sliderrow.h"
#include "ui/label.h"
#include "ui/icon.h"
#include "ui/keys.h"
#include "ui/row_combo_box.h"
#include "widgets/metrics.h"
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
// Native drop-down with actions rather than a fabricated profile catalog.
// The action indices are invariant: a service update while a menu is open
// cannot reinterpret a menu item. Snapshot the selected output on opening.
class ProfileComboBox final : public RowComboBox
{
public:
    enum Choice { KeepCurrent, Default, Import };

    ProfileComboBox()
        : RowComboBox(std::vector<std::string>{tr("Keep current setting"),
                                               tr("Default (no profile)"),
                                               tr("Choose file…")})
    {}

    std::function<void()> onMenuRequested;

protected:
    void pointerPress(const PointerEvent& event) override
    {
        if (event.button == MouseButton::Left && onMenuRequested)
            onMenuRequested();
        RowComboBox::pointerPress(event);
    }
    bool keyPress(const KeyEvent& event) override
    {
        switch (event.key) {
        case key::Down: case key::Up: case key::Space: case key::Return: case key::KeypadEnter:
            if (onMenuRequested)
                onMenuRequested();
            break;
        default: break;
        }
        return RowComboBox::keyPress(event);
    }
};

}
OutputColorPanel::OutputColorPanel(cutefish::display::DisplayClient* client, Window* dialogParent, Mode mode)
    : m_mode(mode), m_client(client), m_dialogParent(dialogParent), m_service(base::dbus::Connection::session(), "org.cutefish.DisplayConfig",
          "/org/cutefish/DisplayConfig1", "org.cutefish.DisplayConfig1")
{
    setName("display:output-color");
    setSpacing(metrics::sectionSpacing);
    setLayoutHints({.fillWidth = true});
    buildColorControls();
    buildHdrPage();
    buildDetails();
    buildComfortControls();
    if (m_client) {
        m_finished = m_client->operationFinished.connect([this](const auto& result) {
            if (m_waiting)
                complete(result.succeeded && !result.degraded, result.message);
        });
        if (m_mode == Mode::HdrPage) {
            m_inline = std::make_unique<InlineHdrComparison>(*m_comparison,
                [this] { revalidateInline(); }, [this] { updateInlineConfirmationUi(); });
            m_comparison->onGeometryChanged = [this] { comparisonGeometryChanged(); };
            m_sample = std::make_unique<HdrSampleSession>(
                [this] { m_client->refresh(); },
                [this] { refresh(); },
                [this] {
                    render();
                    // Fullscreen and inline surfaces never compete.
                    if (m_sample->active())
                        m_inline->hide();
                    else
                        revalidateInline();
                });
            m_sampleStateChanged = m_client->stateChanged.connect([this] {
                m_sample->stateRefreshed(sampleTarget());
                if (m_inlineNeedsState) {
                    m_inlineNeedsState = false;
                    refresh();
                } else {
                    updateInline();
                }
            });
        }
    }
    m_colorChanged = m_service.onSignal("OutputColorChanged", [this](const auto &) {
        if (m_inline) {
            m_inline->hide();
            m_inlineNeedsColor = true;
        }
        if (m_sample && m_sample->active())
            m_sample->stop(tr("The selected HDR display changed. The sample was closed."));
        refresh();
    });
    updateSections();
}

void OutputColorPanel::buildColorControls()
{
    m_colorSection = addChild<Section>(tr("Color and HDR"));
    m_colorSection->setName("display:color-section");
    auto* hdrOverview = m_colorSection->addChild<Card>(Card::Style::List);
    m_hdrOpen = hdrOverview->addChild<NavigationItem>(tr("High dynamic range (HDR)"));
    m_hdrOpen->setName("display:hdr-open");
    m_hdrOpen->onClicked = [this] {
        if (m_state && onOpenHdr)
            onOpenHdr();
    };
    m_feedback = m_colorSection->addChild<Footnote>();
    m_feedback->setColor(ColorId::Text);
    m_feedback->label()->setName("display:color-feedback");

    m_profileGroup = m_colorSection->addChild<ColumnLayout>();
    m_profileGroup->setLayoutHints({.fillWidth = true});
    m_profileGroup->setSpacing(metrics::controlSpacing);
    m_profileCard = m_profileGroup->addChild<Card>(Card::Style::List);
    m_icc = m_profileCard->addChild<InfoRow>(tr("SDR color profile"));
    m_icc->setName("display:sdr-icc");
    m_profileRow = m_profileCard->addChild<ListRow>(tr("SDR color profile"));
    m_profileRow->setInteractive(false);
    auto* picker = m_profileRow->addContent<ProfileComboBox>();
    m_profilePicker = picker;
    m_profilePicker->setName("display:icc-profile");
    m_profileNote = m_profileGroup->addChild<Footnote>();
    picker->onMenuRequested = [this] {
        m_iccMenuSelection = m_state;
        m_iccMenuEpoch = m_selectionEpoch;
    };
    picker->onActivated = [this](int choice) {
        // RowComboBox selects the action item; always restore the model's
        // actual value, including cancellation, failed input and stale menus.
        const auto expected = std::exchange(m_iccMenuSelection, std::nullopt);
        render();
        if (choice == ProfileComboBox::KeepCurrent)
            return;
        if (!expected || m_iccMenuEpoch != m_selectionEpoch
            || !matchesIccSelection(*expected) || !m_profilePicker->isEnabled())
            return;
        if (choice == ProfileComboBox::Default)
            clearProfile();
        else if (choice == ProfileComboBox::Import)
            chooseProfile();
    };
}

void OutputColorPanel::buildHdrPage()
{
    m_hdrEmpty = addChild<NoteCard>(tr("HDR information is unavailable for this display."));
    m_hdrEmpty->setName("display:hdr-empty");
    m_hdrSection = addChild<ColumnLayout>();
    m_hdrSection->setName("display:hdr-controls");
    m_hdrSection->setLayoutHints({.fillWidth = true});
    m_hdrSection->setSpacing(metrics::sectionLabelSpacing);

    m_hdrCard = m_hdrSection->addChild<Card>(Card::Style::List);
    m_hdr = m_hdrCard->addChild<SwitchRow>(tr("High dynamic range (HDR)"));
    m_hdr->setName("display:hdr-switch");
    m_status = m_hdrSection->addChild<Footnote>()->label();
    m_status->setName("display:hdr-status");
    m_hdrFeedback = m_hdrSection->addChild<Footnote>();
    m_hdrFeedback->setColor(ColorId::Text);
    m_hdrFeedback->label()->setName("display:hdr-reason");
    m_hdr->onToggled = [this](bool enabled) {
        if (m_state)
            preview(enabled, m_state->white);
    };

    m_calibration = m_hdrSection->addChild<Card>();
    m_calibration->setName("display:hdr-comparison");
    m_comparison = m_calibration->addChild<HdrComparisonFrames>(m_mode == Mode::HdrPage);
    m_whiteEditor = m_calibration->addChild<HdrWhiteEditor>();
    m_white = m_whiteEditor->field();
    m_whiteSlider = m_whiteEditor->slider();
    m_try = m_whiteEditor->preview();
    auto* explanation = m_calibration->addChild<SecondaryLabel>(tr(
        "Adjust the brightness of ordinary content relative to HDR. This is a visual comparison, not a measurement. Night Light and software dimming can affect it."));
    explanation->setWrap(true);
    explanation->setLayoutHints({.fillWidth = true});
    m_whiteSlider->setValueToolTip([](double value) {
        return format(tr("{n} cd/m²"), {{"n", std::to_string(int(std::lround(value)))}});
    });
    m_whiteSlider->onMoved = [this](double value) {
        if (!canEditWhite())
            return;
        // Local draft only; Preview is the only operation that sends it.
        m_white->setText(std::to_string(std::clamp(int(std::lround(value)), 80, 400)));
    };
    m_white->onTextChanged = [this] { updateWhiteDraft(); };
    m_try->onClicked = [this] {
        if (!canEditWhite())
            return;
        const auto value = whiteDraft();
        if (!value) {
            m_dimFeedback = false;
            m_error = tr("Enter a reference white from 80 to 400 cd/m².");
            render();
            return;
        }
        if (*value == m_state->white)
            return;
        m_inlineWhite.reset();
        // The ordinary modal remains for other operations and for instances
        // where the two real inline planes were not already present.
        if (const auto before = sampleTarget(); before && m_inline && m_inline->readyFor(*before))
            m_inlineWhite = InlineWhitePreview{*before, *value};
        preview(m_state->requested, *value);
    };

    m_inlineConfirmation = m_calibration->addChild<RowLayout>();
    m_inlineConfirmation->setName("display:hdr-inline-confirmation");
    m_inlineConfirmation->setSpacing(metrics::s);
    m_inlineCountdown = m_inlineConfirmation->addChild<Label>();
    m_inlineCountdown->setName("display:hdr-inline-countdown");
    m_inlineCountdown->setWrap(true);
    m_inlineCountdown->setLayoutHints({.fillWidth = true});
    m_inlineRevert = m_inlineConfirmation->addChild<HdrActionButton>(tr("Revert"), false);
    m_inlineRevert->setName("display:hdr-inline-revert");
    m_inlineRevert->onClicked = [this] { finishInlineWhite(false); };
    m_inlineKeep = m_inlineConfirmation->addChild<HdrActionButton>(tr("Keep"), true);
    m_inlineKeep->setName("display:hdr-inline-keep");
    m_inlineKeep->onClicked = [this] { finishInlineWhite(true); };
    m_inlineConfirmation->setVisible(false);

    m_sampleCard = m_hdrSection->addChild<Card>(Card::Style::List);
    m_sampleOpen = m_sampleCard->addChild<NavigationItem>(tr("Full-screen HDR test"));
    m_sampleOpen->setName("display:hdr-sample-open");
    m_sampleOpen->onClicked = [this] {
        if (const auto target = sampleTarget(); target && m_sample)
            m_sample->start(*target);
    };
    m_sampleClose = m_hdrSection->addChild<StandardButton>(tr("Close HDR sample"));
    m_sampleClose->setName("display:hdr-sample-close");
    m_sampleClose->onClicked = [this] {
        if (m_sample)
            m_sample->stop({}, false);
    };
    m_sampleHelp = m_hdrSection->addChild<Footnote>();
    m_sampleHelp->setName("display:hdr-sample-status");
    m_sampleOpen->setVisible(false);
    m_sampleClose->setVisible(false);
    m_sampleHelp->setVisible(false);
}

std::optional<HdrSampleTarget> OutputColorPanel::sampleTarget() const
{
    if (m_leaving || m_mode != Mode::HdrPage || !m_client || !m_outputControlsEnabled || m_waiting
        || !m_client->available() || m_client->busy() || !m_state
        || m_state->id != m_selected || m_state->instance != m_instance
        || m_state->generation != m_generation || m_state->revision != m_revision)
        return {};
    return hdrSampleTarget(m_client->state(), cutefish::display::OutputColorSnapshot{
        *m_state, m_presentation, m_softwareLuminance});
}

std::optional<HdrSampleTarget> OutputColorPanel::comparisonTarget() const
{
    if (m_leaving)
        return {};
    if (!m_inlineWhiteOwned)
        return sampleTarget();
    if (!m_inlineWhite || m_waiting || !m_client || !m_client->available()
        || m_client->busy() || !m_state || m_state->id != m_selected
        || m_state->instance != m_instance || m_state->generation != m_generation
        || m_state->revision != m_revision)
        return {};
    return m_inlineWhite->presented(m_client->state(),
        cutefish::display::OutputColorSnapshot{*m_state, m_presentation, m_softwareLuminance},
        m_client->ownsPreview());
}

bool OutputColorPanel::updateOwnedWhitePreview()
{
    m_inlineWhiteOwned = false;
    if (!m_inlineWhite || !m_client)
        return false;
    auto& intent = *m_inlineWhite;
    const auto& state = m_client->state();
    if (!m_client->ownsPreview()) {
        // Preserve an intent only while its original request is still in
        // flight. Once the token is gone, no later operation may inherit it.
        if (!intent.token.empty() || (!m_client->busy() && !m_waiting))
            m_inlineWhite.reset();
        return false;
    }
    if (!intent.bind(state, true)) {
        // An owned but unexpected acknowledgement must not open a Keep
        // path for a different display, instance, revision or token.
        m_inlineWhiteOwned = true;
        if (!intent.finishing && !m_client->busy()) {
            intent.finishing = true;
            m_client->revert(state.previewToken);
        }
        return true;
    }
    m_inlineWhiteOwned = true;
    if (!intent.finishing && m_selected != intent.before.output && !m_client->busy()) {
        intent.finishing = true;
        m_client->revert(intent.token);
    }
    return true;
}

void OutputColorPanel::updateInlineConfirmationUi()
{
    const bool own = m_inlineWhiteOwned && m_inlineWhite && m_client
        && m_inlineWhite->owns(m_client->state(), m_client->ownsPreview());
    m_inlineConfirmation->setVisible(own);
    m_try->setVisible(m_state && m_state->supported && !own);
    if (!own)
        return;
    const auto& intent = *m_inlineWhite;
    const auto deadline = int64_t(m_client->state().previewDeadlineMs);
    const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    const int seconds = int(std::max<int64_t>(0, (deadline - now + 999) / 1000));
    const auto target = comparisonTarget();
    const bool coherent = !m_inlineNeedsState && !m_inlineNeedsColor && target && m_inline
                       && m_inline->readyFor(*target);
    m_inlineCountdown->setText(intent.finishing ? tr("Waiting for display settings…")
        : cutefish::i18n::trn("The previous settings come back in {n} second.",
                               "The previous settings come back in {n} seconds.", seconds));
    m_inlineKeep->setEnabled(coherent && !intent.finishing && !m_client->busy() && seconds > 0);
    m_inlineRevert->setEnabled(!intent.finishing && !m_client->busy());
}

void OutputColorPanel::finishInlineWhite(bool keep)
{
    if (!m_inlineWhiteOwned || !m_inlineWhite || !m_client || m_client->busy()
        || m_inlineWhite->finishing || !m_inlineWhite->owns(m_client->state(), m_client->ownsPreview()))
        return;
    if (keep) {
        const auto target = comparisonTarget();
        const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
        if (m_inlineNeedsState || m_inlineNeedsColor || !target || !m_inline
            || !m_inline->readyFor(*target) || int64_t(m_client->state().previewDeadlineMs) <= now)
            return;
    }
    m_inlineWhite->finishing = true;
    if (m_inline)
        m_inline->hide();
    if (keep)
        m_client->confirm(m_inlineWhite->token);
    else
        m_client->revert(m_inlineWhite->token);
    updateInlineConfirmationUi();
}

void OutputColorPanel::updateSampleUi()
{
    const bool running = m_sample && m_sample->active();
    const bool installed = m_sample && HdrSampleSession::installed();
    const bool eligible = sampleTarget().has_value();
    const bool supported = m_mode == Mode::HdrPage && m_state && (m_state->supported || m_state->requested);
    m_sampleCard->setVisible(installed && supported && !running);
    m_sampleOpen->setVisible(installed && supported && !running);
    m_sampleOpen->setEnabled(eligible && !running);
    m_sampleClose->setVisible(running);
    const auto message = m_sample ? m_sample->message() : std::string();
    m_sampleHelp->setText(!message.empty() ? message
                          : !installed ? tr("HDR sample viewer is unavailable in this installation.")
                          : running ? tr("Press Esc or click the sample to close it.")
                          : eligible ? tr("Static PQ HDR sample, not a measurement. Night Light and software dimming may affect its appearance; turn them off temporarily if needed.")
                          : tr("The sample requires confirmed HDR, no display mirroring, and settled display settings."));
    m_sampleHelp->setVisible(supported && !m_inlineWhiteOwned && (!eligible || running || !message.empty()));
    if (supported) {
        m_comparison->hdrFrame()->setMessage(
            m_inlineWhiteOwned ? tr("Waiting for live HDR comparison")
                : m_state->active && m_presentation && m_presentation->route == cutefish::display::OutputPresentationRoute::HdrPq
                ? (installed ? tr("Use the full-screen test for HDR") : tr("HDR preview unavailable here"))
                : tr("Enable HDR to compare"));
    }
}

void OutputColorPanel::comparisonGeometryChanged(bool force)
{
    if (m_inline)
        m_inline->geometryChanged(force);
}

void OutputColorPanel::revalidateInline()
{
    if (!m_inline || !InlineHdrComparison::supportedByToolkit() || !m_client
        || m_inlineNeedsState || m_inlineNeedsColor)
        return;
    if (!comparisonTarget() || (m_sample && m_sample->active())) {
        m_inline->hide();
        return;
    }
    m_inlineNeedsState = m_inlineNeedsColor = true;
    // The parent window moved/scrolled or regained focus: require a fresh
    // display state followed by a fresh color snapshot before native mapping.
    m_client->refresh();
}

void OutputColorPanel::updateInline()
{
    if (!m_inline)
        return;
    if (m_inlineNeedsState || m_inlineNeedsColor || (m_sample && m_sample->active()))
        m_inline->hide();
    else
        m_inline->authorize(comparisonTarget());
}

void OutputColorPanel::stopHdrSample()
{
    if (m_inline)
        m_inline->hide();
    if (m_sample && m_sample->active())
        m_sample->stop();
}

void OutputColorPanel::leaveHdrPage()
{
    // Page destruction is deferred until after its navigation callback.
    // Disarm the live above-parent planes now, including an owned white
    // preview; the confirmation owner's destructor will revert its token.
    m_leaving = true;
    stopHdrSample();
    setOutputControlsEnabled(false);
    m_hdrSection->setEnabled(false);
}

std::optional<int> OutputColorPanel::whiteDraft() const
{
    int value = 0;
    const auto &text = m_white->text();
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (error != std::errc() || end != text.data() + text.size() || value < 80 || value > 400)
        return {};
    return value;
}
bool OutputColorPanel::canEditWhite() const
{
    return canEditTransport() && m_outputControlsEnabled && m_state->supported && !m_waiting
        && !(m_sample && m_sample->active());
}
void OutputColorPanel::updateWhiteDraft()
{
    const auto value = whiteDraft();
    if (value)
        m_whiteSlider->setValue(*value);
    m_try->setEnabled(canEditWhite() && (!value || *value != m_state->white));
}

void OutputColorPanel::buildDetails()
{
    auto* toggleCard = m_hdrSection->addChild<Card>(Card::Style::List);
    m_disclosure = toggleCard->addChild<ListRow>();
    m_disclosure->setName("display:color-toggle-details");
    m_chevron = m_disclosure->addContent<TrailingIcon>("chevron-down", 16);
    m_chevron->icon()->setOpacity(0.6);
    m_details = m_hdrSection->addChild<ColumnLayout>();
    m_details->setName("display:color-details");
    m_details->setLayoutHints({.fillWidth = true});
    m_details->setSpacing(metrics::controlSpacing);
    m_disclosure->onClicked = [this] { setDetailsExpanded(!m_details->isVisible()); };
    setDetailsExpanded(false);

    auto* values = m_details->addChild<Card>(Card::Style::List);
    m_encoding = values->addChild<InfoRow>(tr("Output encoding"));
    m_configuredTransport = values->addChild<InfoRow>(tr("Configured output transport"));
    m_configuredTransport->setName("display:configured-transport");
    m_bits = values->addChild<InfoRow>(tr("Scanout depth"));
    m_peak = values->addChild<InfoRow>(tr("HDR target peak luminance"));
    m_effectiveWhite = values->addChild<InfoRow>(tr("Effective SDR reference white"));
    m_headroom = values->addChild<InfoRow>(tr("HDR target headroom"));
    m_headroom->setName("display:hdr-headroom");
    m_detailReason = m_details->addChild<Footnote>();
    m_reset = m_hdrSection->addChild<HdrActionButton>(tr("Reset HDR settings"), false);
    m_reset->setLayoutHints({.horizontalAlignment = Alignment::End});
    m_reset->setName("display:hdr-reset");
    m_reset->onClicked = [this] { preview(false, 203); };

}

void OutputColorPanel::setDetailsExpanded(bool expanded)
{
    m_details->setVisible(expanded);
    m_disclosure->setText(expanded ? tr("Hide HDR details") : tr("HDR details"));
    m_chevron->icon()->setIconName(expanded ? "chevron-up" : "chevron-down");
}

void OutputColorPanel::buildComfortControls()
{
    m_comfortSection = addChild<Section>(tr("Eye comfort"));
    m_comfortSection->setName("display:comfort-section");
    m_dimGroup = m_comfortSection->addChild<ColumnLayout>();
    m_dimGroup->setName("display:dim-group");
    m_dimGroup->setLayoutHints({.fillWidth = true});
    m_dimGroup->setSpacing(metrics::sectionLabelSpacing);
    m_dimCard = m_dimGroup->addChild<Card>(Card::Style::List);
    m_dimSlider = m_dimCard->addChild<SliderRow>(tr("Software dimming"));
    m_dimSlider->setName("display:dim-slider");
    m_dimSlider->setRange(100, 1000);
    m_dimSlider->setStepSize(1);
    m_dimSlider->setCaptions(gainText(100), gainText(1000));
    m_dimSlider->slider()->setValueToolTip([](double value) { return gainText(int(std::lround(value))); });
    m_dimPreview = m_dimGroup->addChild<StandardButton>(tr("Preview software dimming"));
    m_dimPreview->setName("display:dim-preview");
    m_dimSlider->onMoved = [this](double value) {
        if (!canEditDim())
            return;
        m_dimDraft = std::clamp(int(std::lround(value)), 100, 1000);
        // Local draft only. No D-Bus calls while dragging or using arrow keys.
        m_dimSlider->setValue(m_dimDraft);
        const bool dirty = m_dimDraft != m_softwareLuminance->requestedPermille;
        m_dimPreview->setVisible(dirty);
        m_dimPreview->setEnabled(dirty);
    };
    m_dimPreview->onClicked = [this] { previewDim(); };
    m_dimHelp = m_dimGroup->addChild<Footnote>(tr(
        "Dims the image on the selected display without changing its brightness setting. 100% means no dimming."));
    m_dimReason = m_dimGroup->addChild<Footnote>();
    m_dimReason->setName("display:dim-feedback");
    m_dimGroup->setVisible(false);

    m_dimValues = m_dimGroup->addChild<Card>(Card::Style::List);
    m_dimRequested = m_dimValues->addChild<InfoRow>(tr("Requested rendering gain"));
    m_dimRequested->setName("display:dim-requested");
    m_dimApplied = m_dimValues->addChild<InfoRow>(tr("Applied rendering gain"));
    m_dimApplied->setName("display:dim-effective");
    m_dimSaved = m_dimValues->addChild<InfoRow>(tr("Saved rendering gain"));
    m_dimSaved->setName("display:dim-saved");
    m_dimValues->setVisible(false);

    m_nightGroup = m_comfortSection->addChild<ColumnLayout>();
    m_nightGroup->setLayoutHints({.fillWidth = true});
    m_nightGroup->setSpacing(metrics::sectionLabelSpacing);
    m_nightGroup->setVisible(false);
}

void OutputColorPanel::setNightLightAvailable(bool available)
{
    m_nightGroup->setVisible(available);
    updateSections();
}

void OutputColorPanel::setOutputControlsEnabled(bool enabled)
{
    const bool changed = m_outputControlsEnabled != enabled;
    m_outputControlsEnabled = enabled;
    if (!enabled && !m_inlineWhiteOwned)
        stopHdrSample();
    m_colorSection->setEnabled(enabled);
    m_hdrSection->setEnabled(!m_leaving && (enabled || m_inlineWhiteOwned));
    m_dimGroup->setEnabled(enabled);
    // Night Light follows its own service; inline white confirmation is the
    // only enabled action here during an owned pending white transaction.
    if (m_state && (changed || m_inlineWhiteOwned)) {
        render();
        updateInline();
    } else {
        updateInlineConfirmationUi();
    }
}

void OutputColorPanel::updateSections()
{
    const bool overview = m_mode == Mode::Overview;
    m_colorSection->setVisible(overview && m_state.has_value());
    m_hdrSection->setVisible(!overview && m_state.has_value());
    m_hdrEmpty->setVisible(!overview && !m_state.has_value());
    if (!m_state)
        m_dimGroup->setVisible(false);
    m_comfortSection->setVisible(overview && (m_dimGroup->isVisible() || m_nightGroup->isVisible()));
    setVisible(!overview || m_colorSection->isVisible() || m_comfortSection->isVisible());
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
    if (m_sample && m_sample->active())
        m_sample->stop(tr("The selected HDR display changed. The sample was closed."));
    if (m_inline) {
        m_inline->hide();
        m_inlineNeedsState = false;
        m_inlineNeedsColor = available;
    }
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
        setDetailsExpanded(false);
        updateSections();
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
    const bool updateWhite = state && (changedRevision || state->white != m_state->white);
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
    updateSections();
    if (updateWhite)
        m_white->setText(std::to_string(m_state->white));
    render();
    if (m_sample)
        m_sample->colorRefreshed(sampleTarget());
    if (m_inline && !m_inlineNeedsState) {
        m_inlineNeedsColor = false;
        updateInline();
    }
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
    const bool sampleActive = m_sample && m_sample->active();
    const bool sdrPresented = m_presentation ? m_presentation->route == OutputPresentationRoute::Sdr : !s.active;
    const bool hdrPresented = s.active && (!m_presentation || m_presentation->route == OutputPresentationRoute::HdrPq);
    // Switch shows the requested state; the separate status describes real presentation.
    m_hdr->setChecked(s.requested);
    m_hdrCard->setVisible(s.supported || s.requested);
    m_hdr->setVisible(s.supported || s.requested);
    const bool blocked = s.status == "off" && !s.reason.empty();
    m_hdr->setEnabled(routeAvailable && m_outputControlsEnabled && !m_waiting && !sampleActive && ((s.supported && !blocked) || s.requested));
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
    // Do not spend a permanent row announcing a normal active HDR state.
    // Keep requested, blanked, failed, reverted and unavailable feedback.
    m_status->parent()->setVisible(!(hdrPresented && s.requested
                                      && s.status != "failed" && s.status != "reverted"));
    // Navigation describes the presented route, not merely the requested
    // switch. Legacy replies use their original active flag.
    m_hdrOpen->setValue(hdrPresented ? tr("HDR active")
                        : s.requested ? tr("HDR requested")
                        : s.supported && routeAvailable && !blocked ? tr("HDR off")
                        : tr("HDR unavailable"));
    // Failures from a user action remain visible even with the disclosure closed.
    // A steady-state backend explanation belongs with the transport details.
    const std::string reason = s.reason.empty() ? "" : tr(s.reason.c_str());
    const std::string feedback = !m_dimFeedback && !m_error.empty() ? tr(m_error.c_str())
                               : s.status == "failed" || s.status == "reverted" ? reason : "";
    m_hdrFeedback->setText(feedback);
    m_hdrFeedback->setVisible(!feedback.empty());
    m_feedback->setText(m_error.empty() || m_dimFeedback ? "" : tr(m_error.c_str()));
    m_feedback->setVisible(!m_feedback->label()->text().empty());
    m_detailReason->setText(reason);
    m_detailReason->setVisible(!reason.empty() && reason != feedback);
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
    const bool iccSelectable = sdrPresented && s.iccSelectable
                               && !(s.sdrIcc && s.sdrIcc->previewing);
    const bool configuredProfile = s.sdrIcc && s.sdrIcc->configured;
    // Never invent a profile name or enumerate unknown files. The compositor
    // exposes an assignment and presentation state, not a profile catalog.
    m_icc->setValue(iccSelectable ? "" : profile);
    m_profileGroup->setVisible(!profile.empty() || iccSelectable);
    m_profileRow->setVisible(iccSelectable);
    m_profilePicker->setVisible(iccSelectable);
    m_profilePicker->setEnabled(iccSelectable && !m_waiting);
    m_profilePicker->setCurrentIndex(configuredProfile ? ProfileComboBox::KeepCurrent : ProfileComboBox::Default);
    m_profilePicker->setDisplayText(configuredProfile ? tr("Custom profile") : tr("Default"));
    m_profileNote->setText(iccSelectable && configuredProfile && s.sdrIcc && !s.sdrIcc->active ? profile : "");
    m_profileNote->setVisible(!m_profileNote->label()->text().empty());
    m_calibration->setVisible(s.supported);
    m_whiteEditor->setVisible(s.supported);
    m_try->setVisible(s.supported && !m_inlineWhiteOwned);
    m_reset->setVisible(s.supported || s.requested || s.white != 203);
    m_white->setEnabled(canEditWhite());
    m_whiteSlider->setEnabled(canEditWhite());
    updateWhiteDraft();
    m_reset->setEnabled(routeAvailable && m_outputControlsEnabled && !m_waiting && !sampleActive && (s.requested || s.white != 203));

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
    m_dimPreview->setVisible(dimEditor && m_dimDraft != dim->requestedPermille);
    m_dimPreview->setEnabled(canEditDim() && m_dimDraft != dim->requestedPermille);
    m_dimCard->setVisible(dimEditor);
    m_dimHelp->setVisible(dimEditor);
    m_dimReason->setText(m_dimFeedback && !m_error.empty() ? tr(m_error.c_str())
                        : showDim && !dimEditor ? tr(dim->reason.c_str()) : "");
    m_dimReason->setVisible(!m_dimReason->label()->text().empty());
    // Keep gain diagnostics with software dimming, and show them only when
    // a material discrepancy or non-presented request needs explanation.
    const bool gainMismatch = showDim && (dim->requestedPermille != dim->confirmedPermille
                     || !dim->effectivePermille || *dim->effectivePermille != dim->requestedPermille);
    m_dimValues->setVisible(gainMismatch);
    m_dimGroup->setVisible(dimEditor || m_dimReason->isVisible() || gainMismatch);
    updateSampleUi();
    updateInlineConfirmationUi();
    updateSections();
}
void OutputColorPanel::preview(bool hdr, int white)
{
    if (!canEditTransport() || !m_outputControlsEnabled || m_waiting || (m_sample && m_sample->active()))
        return;
    m_dimFeedback = false;
    m_error.clear();
    m_waiting = true;
    if (m_inline)
        m_inline->hide();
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
           && !(m_state->sdrIcc && m_state->sdrIcc->previewing)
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
    m_dimFeedback = false;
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
    m_dimFeedback = false;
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
    m_dimFeedback = true;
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
    if (!success && m_inlineWhite && (!m_client || !m_client->ownsPreview()))
        m_inlineWhite.reset();
    m_error = success ? "" : error.empty() ? tr("The display rejected the color change.") : error;
    render();
    refresh();
}
}
