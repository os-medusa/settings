// SPDX-License-Identifier: BSD-3-Clause
#include "colorpanel.h"
#include <charconv>
#include "base/i18n.h"
#include "ui/label.h"
#include "ui/text_field.h"
#include "widgets/listrow.h"
#include "widgets/standardbutton.h"
using namespace cutefish;
using namespace cutefish::ui;
using cutefish::i18n::format;
using cutefish::i18n::tr;
namespace settings {
OutputColorPanel::OutputColorPanel()
    : m_service(base::dbus::Connection::session(), "org.cutefish.DisplayConfig",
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
    m_bits = addChild<InfoRow>(tr("Scanout depth"));
    m_peak = addChild<InfoRow>(tr("HDR target peak luminance"));
    m_effectiveWhite = addChild<InfoRow>(tr("Effective SDR reference white"));
    auto *row = addChild<TextFieldRow>(tr("SDR reference white (cd/m²)"), 80);
    m_white = row->field();
    m_white->setMaximumLength(3);
    m_white->setName("display:hdr-white");
    m_try = addChild<StandardButton>(tr("Preview reference white"));
    m_try->setName("display:hdr-preview-white");
    m_reset = addChild<StandardButton>(tr("Reset display color"));
    m_reset->setName("display:hdr-reset");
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
    m_finished = m_service.onSignal("OperationFinished", [this](const base::dbus::Message &msg) {
        if (!m_waiting)
            return;
        std::string token, error;
        bool ok = false, degraded = false;
        uint32_t code = 0;
        if (!msg.read(token, ok, degraded, code, error))
            return;
        if (m_token.empty()) {
            if (m_early.size() < 16)
                m_early[token] = { ok, error };
        } else if (m_token == token)
            complete(ok, error);
    });
    m_colorChanged = m_service.onSignal("OutputColorChanged", [this](const auto &) { refresh(); });
    setVisible(false);
}
void OutputColorPanel::selectOutput(
    std::string id, std::string instance, uint64_t generation, uint64_t revision, bool available)
{
    if (!available)
        id.clear();
    if (id == m_selected && instance == m_instance && generation == m_generation
        && revision == m_revision)
        return;
    const bool newOwner = instance != m_instance || !available;
    if (newOwner) {
        m_write = {};
        m_waiting = false;
        m_early.clear();
        m_token.clear();
    }
    const bool changed = id != m_selected || newOwner;
    m_selected = std::move(id);
    m_instance = std::move(instance);
    m_generation = generation;
    m_revision = revision;
    m_read = {};
    ++m_query;
    if (changed) {
        m_error.clear();
        m_state.reset();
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
        auto state = outputcolor::read(r.value<std::string>().value_or(""), m_selected);
        if (state
            && (state->instance != m_instance || state->generation != m_generation
                || state->revision != m_revision))
            state.reset(); // A newer topology signal will refresh the correct output.
        present(std::move(state));
    });
}

void OutputColorPanel::present(std::optional<outputcolor::State> state)
{
    const bool updateWhite = state
        && (!m_state || state->id != m_state->id || state->white != m_state->white
            || !m_white->hasFocus());
    m_state = std::move(state);
    setVisible(m_state.has_value());
    if (updateWhite)
        m_white->setText(std::to_string(m_state->white));
    render();
}

void OutputColorPanel::render()
{
    if (!m_state)
        return;
    const auto &s = *m_state;
    // Switch shows the requested state; the separate status describes real presentation.
    m_hdr->setChecked(s.requested);
    const bool blocked = s.status == "off" && !s.reason.empty();
    m_hdr->setEnabled(!m_waiting && ((s.supported && !blocked) || s.requested));
    m_status->setText(s.active       ? tr("HDR is active.")
            : s.requested            ? tr("HDR requested; SDR output is active.")
            : s.status == "reverted" ? tr("HDR change reverted; SDR output is active.")
            : s.status == "failed"   ? tr("HDR could not be activated.")
            : !s.supported           ? tr("HDR is not available on this output.")
            : !s.reason.empty()      ? tr("HDR is unavailable in the current configuration.")
                                     : tr("HDR supported; SDR output is active."));
    m_reason->setText(!m_error.empty() ? tr(m_error.c_str()) : s.reason.empty() ? "" : tr(s.reason.c_str()));
    m_reason->setVisible(!m_reason->text().empty());
    m_encoding->setValue(s.encoding);
    m_bits->setValue(s.scanoutBits > 0
            ? format(tr("{n} bits per channel"), { { "n", std::to_string(s.scanoutBits) } })
            : tr("Not reported"));
    m_peak->setValue(s.peak > 0 ? std::to_string(s.peak) + " cd/m²" : "");
    m_peak->setVisible(s.peak > 0);
    m_effectiveWhite->setValue(
        s.active && s.effectiveWhite > 0 ? std::to_string(s.effectiveWhite) + " cd/m²" : "");
    m_effectiveWhite->setVisible(s.active && s.effectiveWhite > 0);
    m_white->setEnabled(s.supported && !m_waiting);
    m_try->setEnabled(s.supported && !m_waiting);
    m_reset->setEnabled(!m_waiting && (s.requested || s.white != 203));
}
void OutputColorPanel::preview(bool hdr, int white)
{
    if (!m_state || m_waiting)
        return;
    m_error.clear();
    m_waiting = true;
    m_token.clear();
    m_early.clear();
    render();
    submitPreview(*m_state, hdr, white);
}

void OutputColorPanel::submitPreview(const outputcolor::State &s, bool hdr, int white)
{
    m_write = m_service.callAsync(
        "PreviewOutputColor",
        [this](const base::dbus::Reply &r) {
            auto token = r.value<std::string>();
            if (r.isError() || !token || token->empty()) {
                complete(false, r.error().message);
                return;
            }
            m_token = *token;
            auto it = m_early.find(*token);
            if (it != m_early.end()) {
                auto result = it->second;
                complete(result.first, result.second);
            } else
                m_early.clear();
        },
        s.instance, s.generation, s.revision, s.id, hdr, int32_t(white));
}
void OutputColorPanel::complete(bool success, const std::string &error)
{
    m_waiting = false;
    m_token.clear();
    m_early.clear();
    m_error = success ? "" : error.empty() ? tr("The display rejected the color change.") : error;
    render();
    refresh();
}
}
