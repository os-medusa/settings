// SPDX-License-Identifier: BSD-3-Clause
#pragma once

#include <functional>
#include <memory>
#include "base/process.h"
#include "base/timer.h"
#include "hdrsampletarget.h"

namespace settings {

// Owns a single local sample process. The viewer exposes a black sentinel and
// waits for GO; each guard uses native service data from the pinned output.
// It never changes compositor settings, or claims to measure the display.
class HdrSampleSession
{
public:
    HdrSampleSession(std::function<void()> refreshState, std::function<void()> refreshColor,
                     std::function<void()> changed);
    ~HdrSampleSession();
    static bool installed();
    bool active() const { return m_target.has_value() || m_stopping; }
    const std::string& message() const { return m_message; }
    void start(const HdrSampleTarget& target);
    void stop(std::string message = {}, bool immediate = true);
    void stateRefreshed(const std::optional<HdrSampleTarget>& target);
    void colorRefreshed(const std::optional<HdrSampleTarget>& target);
private:
    bool check(const std::optional<HdrSampleTarget>& target);
    void output(std::string_view bytes);
    std::function<void()> m_refreshState, m_refreshColor, m_changed;
    std::unique_ptr<cutefish::base::Process> m_process;
    std::optional<HdrSampleTarget> m_target;
    HdrSampleProtocol m_protocol;
    cutefish::base::Timer m_deadline;
    std::string m_message;
    bool m_stopping = false;
};

} // namespace settings
