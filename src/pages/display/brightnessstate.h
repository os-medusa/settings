// SPDX-License-Identifier: BSD-3-Clause
#pragma once

#include <optional>
#include <string>
#include <utility>

namespace settings {

// Physical brightness is owned by cutefish-services. A delayed user edit must
// not survive changing the selected connector or losing the readable device.
class BrightnessState {
public:
    using Write = std::pair<std::string, int>;

    bool select(const std::string& id)
    {
        if (id == m_id)
            return false;
        m_id = id;
        observe(std::nullopt);
        return true;
    }

    const std::string& id() const { return m_id; }
    const std::optional<int>& value() const { return m_value; }
    bool pending() const { return m_edit.has_value(); }

    bool observe(std::optional<int> value)
    {
        if (m_id.empty() || !value || *value < 0 || *value > 100) {
            value.reset();
            m_edit.reset();
        }
        return std::exchange(m_value, value) != value;
    }

    bool edit(int value)
    {
        if (!m_value || value < 1 || value > 100)
            return false;
        m_edit = Write{m_id, value};
        return true;
    }

    std::optional<Write> take() { return std::exchange(m_edit, std::nullopt); }

private:
    std::string m_id;
    std::optional<int> m_value;
    std::optional<Write> m_edit;
};

} // namespace settings
