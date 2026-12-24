// SPDX-License-Identifier: BSD-3-Clause
#pragma once
#include <map>
#include "base/dbus.h"
#include "pages/display/outputcolor.h"
#include "widgets/card.h"

namespace cutefish::ui {
class Label;
class TextField;
}
namespace settings {
class SwitchRow;
class InfoRow;
class StandardButton;
class OutputColorPanel : public Card {
public:
    OutputColorPanel();
    void selectOutput(
        std::string id, std::string instance, uint64_t generation, uint64_t revision, bool available);

protected:
    // Separate presentation and the D-Bus send: the real widgets can also be
    // exercised headless without pretending a physical monitor is present.
    void present(std::optional<outputcolor::State> state);
    virtual void submitPreview(const outputcolor::State &, bool hdr, int white);
    void complete(bool success, const std::string &error);

private:
    void refresh();
    void render();
    void preview(bool hdr, int white);
    cutefish::base::dbus::Proxy m_service;
    cutefish::base::dbus::Match m_finished, m_colorChanged;
    cutefish::base::dbus::PendingCall m_read, m_write;
    std::optional<outputcolor::State> m_state;
    std::string m_selected, m_instance, m_error, m_token;
    uint64_t m_generation = 0, m_revision = 0, m_query = 0;
    bool m_waiting = false;
    std::map<std::string, std::pair<bool, std::string>> m_early;
    SwitchRow *m_hdr;
    InfoRow *m_encoding;
    InfoRow *m_bits;
    InfoRow *m_peak;
    InfoRow *m_effectiveWhite;
    cutefish::ui::Label *m_status;
    cutefish::ui::Label *m_reason;
    cutefish::ui::TextField *m_white;
    StandardButton *m_try;
    StandardButton *m_reset;
};
}
