// SPDX-License-Identifier: BSD-3-Clause
#pragma once
#include <memory>
#include <functional>
#include "base/signal.h"
#include "base/dbus.h"
#include "cutefish/display/output_color.h"
#include "cutefish/display/display_client.h"
#include "widgets/card.h"
#include "widgets/sections.h"
#include "hdrsampletarget.h"

namespace cutefish::ui {
class Label;
class TextField;
class FileChooser;
class Window;
class Slider;
class DialogButton;
class RowLayout;
class RowComboBox;
}
namespace settings {
class SwitchRow;
class InfoRow;
class TextFieldRow;
class StandardButton;
class SliderRow;
class ListRow;
class TrailingIcon;
class NavigationItem;
class HdrSampleSession;
class HdrComparisonFrames;
class HdrWhiteEditor;
class InlineHdrComparison;

// Two visual sections share one preview owner. Night Light is session-wide:
// DisplayPage supplies its controls and service independently of output color.
class OutputColorPanel : public cutefish::ui::ColumnLayout {
public:
    enum class Mode { Overview, HdrPage };
    explicit OutputColorPanel(cutefish::display::DisplayClient* client = nullptr,
                              cutefish::ui::Window* dialogParent = nullptr,
                              Mode mode = Mode::Overview);
    std::function<void()> onOpenHdr;
    ~OutputColorPanel() override;
    cutefish::ui::ColumnLayout* nightLightHost() const { return m_nightGroup; }
    void setNightLightAvailable(bool available);
    void setOutputControlsEnabled(bool enabled);
    void stopHdrSample();
    void leaveHdrPage();
    void comparisonGeometryChanged(bool force = false);
    bool updateOwnedWhitePreview();
    void selectOutput(
        std::string id, std::string instance, uint64_t generation, uint64_t revision, bool available);

protected:
    // Separate presentation and the D-Bus send: the real widgets can also be
    // exercised headless without pretending a physical monitor is present.
    void present(std::optional<cutefish::display::OutputColorState> state);
    void presentSnapshot(std::optional<cutefish::display::OutputColorSnapshot> snapshot);
    virtual void submitPreview(const cutefish::display::OutputColorState &, bool hdr, int white);
    virtual void submitIccPreview(const cutefish::display::OutputColorState &,
                                  const cutefish::base::dbus::UnixFd &fd);
    virtual void submitClearIcc(const cutefish::display::OutputColorState &);
    virtual void submitDimPreview(const cutefish::display::OutputColorSnapshot &, int gainPermille);
    void previewIccFile(const cutefish::display::OutputColorState &expected, const std::string& path);
    void complete(bool success, const std::string &error);

private:
    void buildColorControls();
    void buildHdrPage();
    std::optional<HdrSampleTarget> sampleTarget() const;
    void updateSampleUi();
    void updateWhiteDraft();
    void revalidateInline();
    void updateInline();
    std::optional<HdrSampleTarget> comparisonTarget() const;
    void updateInlineConfirmationUi();
    void finishInlineWhite(bool keep);
    std::optional<int> whiteDraft() const;
    bool canEditWhite() const;
    void buildDetails();
    void buildComfortControls();
    void setDetailsExpanded(bool expanded);
    void updateSections();
    void refresh();
    void render();
    void preview(bool hdr, int white);
    void chooseProfile();
    void clearProfile();
    void previewDim();
    bool canEditTransport() const;
    bool canEditDim() const;
    bool matchesIccSelection(const cutefish::display::OutputColorState& expected) const;
    const Mode m_mode;
    cutefish::display::DisplayClient* m_client;
    cutefish::ui::Window* m_dialogParent;
    cutefish::base::dbus::Proxy m_service;
    cutefish::base::dbus::Match m_colorChanged;
    cutefish::base::Subscription m_finished, m_sampleStateChanged;
    cutefish::base::dbus::PendingCall m_read;
    std::unique_ptr<cutefish::ui::FileChooser> m_chooser;
    std::optional<cutefish::display::OutputColorState> m_state;
    // Menu actions stay bound to the output and revision that opened them.
    std::optional<cutefish::display::OutputColorState> m_iccMenuSelection;
    uint64_t m_iccMenuEpoch = 0;
    std::optional<cutefish::display::OutputPresentationState> m_presentation;
    std::optional<cutefish::display::SoftwareLuminanceState> m_softwareLuminance;
    int m_dimDraft = 1000;
    std::string m_selected, m_instance, m_error;
    uint64_t m_generation = 0, m_revision = 0, m_query = 0, m_selectionEpoch = 0;
    bool m_waiting = false;
    bool m_leaving = false;
    bool m_outputControlsEnabled = true;
    std::unique_ptr<HdrSampleSession> m_sample;
    std::unique_ptr<InlineHdrComparison> m_inline;
    bool m_inlineNeedsState = false, m_inlineNeedsColor = false;
    std::optional<InlineWhitePreview> m_inlineWhite;
    bool m_inlineWhiteOwned = false;
    bool m_dimFeedback = false;
    Section *m_colorSection, *m_comfortSection;
    Card *m_hdrCard, *m_calibration, *m_dimCard, *m_dimValues;
    NoteCard *m_hdrEmpty;
    cutefish::ui::ColumnLayout *m_hdrSection;
    NavigationItem *m_hdrOpen;
    Footnote *m_feedback, *m_hdrFeedback, *m_detailReason, *m_dimHelp, *m_dimReason;
    Card *m_profileCard;
    ListRow *m_profileRow;
    Footnote *m_profileNote;
    cutefish::ui::ColumnLayout *m_profileGroup, *m_details, *m_dimGroup, *m_nightGroup;
    ListRow *m_disclosure;
    TrailingIcon *m_chevron;
    SwitchRow *m_hdr;
    InfoRow *m_encoding;
    InfoRow *m_configuredTransport;
    InfoRow *m_bits;
    InfoRow *m_peak;
    InfoRow *m_effectiveWhite;
    InfoRow *m_headroom;
    InfoRow *m_icc;
    HdrComparisonFrames *m_comparison;
    HdrWhiteEditor *m_whiteEditor;
    cutefish::ui::Label *m_status;
    cutefish::ui::TextField *m_white;
    cutefish::ui::Slider *m_whiteSlider;
    cutefish::ui::DialogButton *m_try, *m_reset, *m_inlineKeep, *m_inlineRevert;
    cutefish::ui::RowLayout *m_inlineConfirmation;
    cutefish::ui::Label *m_inlineCountdown;
    NavigationItem *m_sampleOpen;
    StandardButton *m_sampleClose;
    Card *m_sampleCard;
    Footnote *m_sampleHelp;
    cutefish::ui::RowComboBox *m_profilePicker;
    InfoRow *m_dimRequested;
    InfoRow *m_dimApplied;
    InfoRow *m_dimSaved;
    SliderRow *m_dimSlider;
    StandardButton *m_dimPreview;
};
}
