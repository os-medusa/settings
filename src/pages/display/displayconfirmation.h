// SPDX-License-Identifier: BSD-3-Clause
#pragma once
#include <memory>
#include "base/i18n.h"
#include "cutefish/display/screen.h"
#include "ui/dialog_window.h"

namespace settings {
class DisplayConfirmation
{
public:
    DisplayConfirmation(cutefish::display::Screen& screen, cutefish::ui::Window& window)
        : m_screen(screen), m_window(window) {}
    ~DisplayConfirmation()
    {
        m_dialog.reset();
        // An unacknowledged request may still be in flight; the compositor's
        // own deadline is authoritative then. Never revert an unowned token.
        if (m_screen.pendingConfirmation() && !m_screen.busy())
            m_screen.revert();
    }
    void update(bool showModal = true)
    {
        using cutefish::i18n::tr;
        using cutefish::i18n::trn;
        if (!showModal || !m_screen.pendingConfirmation()) {
            m_dialog.reset();
            return;
        }
        const int seconds = m_screen.confirmationSeconds();
        std::string text = trn("The previous settings come back in {n} second.",
                               "The previous settings come back in {n} seconds.", seconds);
        if (!m_screen.error().empty())
            text = m_screen.error() + "\n" + text;
        if (m_dialog && m_dialog->window()) {
            m_dialog->setText(text);
            return;
        }
        if (m_screen.busy() || (m_dialog && !m_screen.client().ownsResultPreview()))
            return;
        m_dialog = std::make_unique<cutefish::ui::ConfirmDialog>(
                &m_window, tr("Keep these display settings?"), text);
        m_dialog->setCancelText(tr("Revert"));
        m_dialog->setConfirmText(tr("Keep"));
        m_dialog->onAccepted = [this] { m_screen.keep(); };
        m_dialog->onRejected = [this] { m_screen.revert(); };
        m_dialog->show();
    }
private:
    cutefish::display::Screen& m_screen;
    cutefish::ui::Window& m_window;
    std::unique_ptr<cutefish::ui::ConfirmDialog> m_dialog;
};
} // namespace settings
