// SPDX-License-Identifier: BSD-3-Clause
#include "outputcolor.h"
#include <charconv>
#include <cmath>
#include "base/json.h"

namespace settings::outputcolor {
using cutefish::base::json::Value;
std::optional<State> read(const std::string &json, const std::string &selected)
{
    if (selected.empty() || json.size() > 1024 * 1024)
        return {};
    auto doc = Value::parse(json);
    if (!doc || (*doc)["version"].toDouble() != 1 || !(*doc)["outputs"].isArray())
        return {};
    State s;
    s.instance = (*doc)["instance"].toString();
    auto number = [](std::string text, uint64_t &value) {
        auto [end, e] = std::from_chars(text.data(), text.data() + text.size(), value);
        return e == std::errc {} && end == text.data() + text.size();
    };
    if (s.instance.empty() || !number((*doc)["generation"].toString(), s.generation)
        || !number((*doc)["revision"].toString(), s.revision))
        return {};
    for (const auto &row : (*doc)["outputs"].toArray()) {
        if (row["id"].toString() != selected)
            continue;
        auto white = row["referenceWhite"].toDouble();
        if (!row["supported"].isBool() || !row["requested"].isBool() || !row["active"].isBool()
            || !std::isfinite(white) || white < 80 || white > 400 || std::trunc(white) != white)
            return {};
        s.id = selected;
        s.status = row["status"].toString();
        s.reason = row["reason"].toString();
        s.encoding = row["outputEncoding"].toString();
        s.supported = row["supported"].toBool();
        s.requested = row["requested"].toBool();
        s.active = row["active"].toBool();
        s.white = int(white);
        s.effectiveWhite = int(row["effectiveReferenceWhite"].toInt());
        s.scanoutBits = int(row["scanoutBitsPerChannel"].toInt());
        s.peak = int(row["targetPeakLuminance"].toInt());
        return s;
    }
    return {};
}
}
