// SPDX-License-Identifier: BSD-3-Clause
#include <algorithm>
#include <memory>
#include "base/i18n.h"
#include "cutefish/display/screen.h"
#include "colorpanel.h"
#include "displayconfirmation.h"
#include "widgets/card.h"
#include "widgets/sections.h"
#include "widgets/standardbutton.h"
#include "window/page.h"
#include "window/pagelist.h"
#include "window/settingswindow.h"

using namespace cutefish::display;
using cutefish::i18n::tr;

namespace settings {
namespace {
class HdrPage final : public Page
{
public:
    explicit HdrPage(SettingsWindow& window)
        : Page(window, tr("HDR"))
        , m_target(window.hdrTarget())
        , m_confirmation(m_screen, window.window())
    {
        m_name = content()->addChild<SectionLabel>();
        m_name->setName("display:hdr-output-name");
        m_unavailable = content()->addChild<NoteCard>(
            tr("Choose a display in Display settings first."));
        m_unavailable->setName("display:hdr-target-unavailable");
        m_choose = content()->addChild<StandardButton>(tr("Choose a display"));
        m_choose->setName("display:hdr-choose-output");
        m_choose->onClicked = [this] { settingsWindow().switchToPage("display"); };
        m_panel = content()->addChild<OutputColorPanel>(
            &m_screen.client(), &window.window(), OutputColorPanel::Mode::HdrPage);
        m_subscription = m_screen.stateChanged.connect([this] { update(); });
        update();
    }
    ~HdrPage() override { m_subscription = {}; }
    void aboutToLeave() override
    {
        m_subscription.reset();
        m_panel->stopHdrSample();
        m_panel->setOutputControlsEnabled(false);
    }

private:
    void update()
    {
        auto& client = m_screen.client();
        const auto& state = client.state();
        const bool pinned = m_target && client.available()
                    && m_target->instance == state.instanceId
                    && m_target->generation == state.topologyGeneration;
        const auto& model = m_screen.outputModel();
        int row = 0;
        while (row < model.count() && (!pinned || model.id(row) != m_target->id))
            ++row;
        const bool valid = pinned && row < model.count();
        m_name->setText(valid ? model.name(row) : "");
        m_name->setVisible(valid);
        m_unavailable->setVisible(!valid);
        m_unavailable->setText(!m_target ? tr("Choose a display in Display settings first.")
                               : !client.loaded() ? tr("Reading display settings…")
                               : tr("The selected display changed. Choose a display again."));
        m_choose->setVisible(!valid && (!m_target || client.loaded()));
        m_panel->selectOutput(valid ? m_target->id : std::string(), state.instanceId,
                              state.topologyGeneration, state.appliedRevision, valid);
        m_panel->setVisible(valid);
        m_panel->setOutputControlsEnabled(valid && !m_screen.busy()
                            && !m_screen.pendingConfirmation() && state.previewToken.empty());
        m_confirmation.update();
    }

    Screen m_screen;
    const std::optional<SettingsWindow::DisplayTarget> m_target;
    SectionLabel* m_name;
    NoteCard* m_unavailable;
    StandardButton* m_choose;
    OutputColorPanel* m_panel;
    DisplayConfirmation m_confirmation;
    cutefish::base::Subscription m_subscription;
};
}
static const PageRegistration registration("displayhdr", [](SettingsWindow& window) -> std::unique_ptr<Page> {
    return std::make_unique<HdrPage>(window);
});
} // namespace settings
