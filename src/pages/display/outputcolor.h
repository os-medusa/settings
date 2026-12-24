// SPDX-License-Identifier: BSD-3-Clause
#pragma once
#include <cstdint>
#include <optional>
#include <string>

namespace settings::outputcolor {
struct State {
    std::string instance, id, status, reason, encoding;
    uint64_t generation = 0, revision = 0;
    bool supported = false, requested = false, active = false;
    int white = 203, effectiveWhite = 0, scanoutBits = 0, peak = 0;
};
// Reads only the selected physical output; old or malformed replies never enable controls.
std::optional<State> read(const std::string &json, const std::string &selected);
}
