// SPDX-License-Identifier: BSD-3-Clause
#include "hdrsample.h"
#include "base/i18n.h"
#include <chrono>
#include <unistd.h>

using cutefish::i18n::tr;
using namespace std::chrono_literals;

namespace settings {
namespace {
#ifdef SETTINGS_HDR_PREVIEW_PATH
constexpr const char* executable = SETTINGS_HDR_PREVIEW_PATH;
#else
constexpr const char* executable = nullptr;
#endif
}

HdrSampleSession::HdrSampleSession(std::function<void()> refreshState,
                                   std::function<void()> refreshColor,
                                   std::function<void()> changed)
    : m_refreshState(std::move(refreshState)), m_refreshColor(std::move(refreshColor)),
      m_changed(std::move(changed))
{
    m_deadline.setSingleShot(true);
    m_deadline.onTimeout = [this] {
        if (m_stopping) {
            // Reap asynchronously through Process::onFinished.
            if (m_process)
                m_process->kill();
        } else {
            stop(tr("The HDR sample timed out."));
        }
    };
}

HdrSampleSession::~HdrSampleSession()
{
    m_deadline.stop();
    // Process destructor kills and reaps a still-running child. Do not let a
    // page or Settings exit leave the separately mapped surface alive.
    m_process.reset();
}

bool HdrSampleSession::installed()
{
    return executable && access(executable, X_OK) == 0;
}

void HdrSampleSession::start(const HdrSampleTarget& target)
{
    if (active() || !installed())
        return;
    m_message.clear();
    m_protocol = {};
    m_target = target;
    m_process = std::make_unique<cutefish::base::Process>();
    m_process->setStandardInputOpen(true);
    m_process->onStandardOutput = [this](std::string_view bytes) { output(bytes); };
    m_process->onFinished = [this](int code, bool crashed) {
        m_deadline.stop();
        if (!m_stopping && (crashed || code != 0))
            m_message = tr("The HDR sample could not be shown safely.");
        m_stopping = false;
        m_target.reset();
        m_changed();
    };
    // A fixed installed executable and argv, never a shell or a user path.
    if (!m_process->start(executable, {"--output", target.waylandName,
                                     "--peak", std::to_string(target.peak),
                                     "--sdr-white", std::to_string(target.white)})) {
        m_target.reset();
        m_message = tr("Could not start the HDR sample viewer.");
    } else {
        // Viewer also has its own shorter hard deadline.
        m_deadline.setInterval(65s);
        m_deadline.start();
    }
    m_changed();
}

void HdrSampleSession::stop(std::string message, bool immediate)
{
    if (!active() || m_stopping)
        return;
    m_stopping = true;
    m_target.reset();
    m_message = std::move(message);
    if (m_process && m_process->isRunning()) {
        m_process->writeStandardInput("STOP 1\n");
        m_process->closeStandardInput();
        if (immediate)
            m_process->terminate();
        m_deadline.setInterval(250ms);
        m_deadline.start();
    } else {
        m_stopping = false;
        m_deadline.stop();
    }
    m_changed();
}

bool HdrSampleSession::check(const std::optional<HdrSampleTarget>& target)
{
    if (!m_target || m_stopping)
        return false;
    if (!target || *target != *m_target) {
        stop(tr("The selected HDR display changed. The sample was closed."));
        return false;
    }
    return true;
}
void HdrSampleSession::stateRefreshed(const std::optional<HdrSampleTarget>& target)
{
    if (check(target) && m_protocol.stateVerified())
        m_refreshColor();
}

void HdrSampleSession::colorRefreshed(const std::optional<HdrSampleTarget>& target)
{
    if (!check(target) || !m_protocol.authorize())
        return;
    if (!m_process->writeStandardInput("GO 1\n"))
        stop(tr("Could not start the HDR sample viewer."));
}

void HdrSampleSession::output(std::string_view bytes)
{
    if (!m_target || m_stopping)
        return;
    switch (m_protocol.receive(bytes)) {
    case HdrSampleProtocol::Event::Ready:
        // DisplayConfig GetState and OutputColorState must be refreshed in
        // sequence after READY, not reconstructed from cached UI labels.
        m_refreshState();
        break;
    case HdrSampleProtocol::Event::Shown:
        // Protocol/source presentation only, not a measurement of a panel.
        m_changed();
        break;
    case HdrSampleProtocol::Event::Invalid:
        stop(tr("The HDR sample could not be shown safely."));
        break;
    default: break;
    }
}
} // namespace settings
