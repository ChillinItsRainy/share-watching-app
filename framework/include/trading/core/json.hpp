// SPDX-License-Identifier: Apache-2.0
// JSON adapter (NTF spec §2.1: nlohmann/json behind an adapter).
#pragma once

#include <string>
#include <string_view>

#include <nlohmann/json.hpp>

#include "trading/core/result.hpp"

namespace trading {

using Json = nlohmann::json;

inline Result<Json> parse_json(std::string_view text) {
    try {
        return Json::parse(text.begin(), text.end());
    } catch (const std::exception& e) {
        return Error(ErrorCode::InvalidConfiguration, std::string("JSON parse error: ") + e.what(), "json");
    }
}

}  // namespace trading
