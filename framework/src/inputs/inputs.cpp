// SPDX-License-Identifier: Apache-2.0
#include <cctype>
#include <cmath>

#include "trading/inputs/inputs.hpp"

namespace trading {

std::string_view to_string(InputType t) noexcept {
    switch (t) {
        case InputType::Bool: return "bool";
        case InputType::Int: return "int";
        case InputType::Float: return "float";
        case InputType::String: return "string";
        case InputType::Source: return "source";
        case InputType::Enum: return "enum";
        case InputType::Color: return "color";
        case InputType::Timeframe: return "timeframe";
        case InputType::Session: return "session";
        case InputType::DateTime: return "datetime";
    }
    return "string";
}

namespace {
bool valid_key(const std::string& k) {
    if (k.empty()) return false;
    for (char c : k)
        if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '_')) return false;
    return true;
}

Result<void> check_value(const InputDef& d, const Json& v) {
    auto wrong = [&] {
        return Error(ErrorCode::InvalidConfiguration, "input '" + d.key + "' has the wrong JSON type", "inputs");
    };
    switch (d.type) {
        case InputType::Bool:
            if (!v.is_boolean()) return wrong();
            break;
        case InputType::Int: {
            if (!v.is_number_integer()) return wrong();
            const double x = static_cast<double>(v.get<std::int64_t>());
            if ((d.min.has_value() && x < d.min.value()) || (d.max.has_value() && x > d.max.value()))
                return Error(ErrorCode::InvalidArgument, "input '" + d.key + "' is out of range", "inputs");
            break;
        }
        case InputType::Float: {
            if (!v.is_number()) return wrong();
            const double x = v.get<double>();
            if (!std::isfinite(x)) return Error(ErrorCode::InvalidArgument, "input '" + d.key + "' must be finite", "inputs");
            if ((d.min.has_value() && x < d.min.value()) || (d.max.has_value() && x > d.max.value()))
                return Error(ErrorCode::InvalidArgument, "input '" + d.key + "' is out of range", "inputs");
            break;
        }
        case InputType::String:
        case InputType::Timeframe:
        case InputType::Color:
            if (!v.is_string()) return wrong();
            break;
        case InputType::Source:
        case InputType::Enum: {
            if (!v.is_string()) return wrong();
            bool ok = d.options.empty();
            for (const auto& o : d.options) ok = ok || o.key == v.get<std::string>();
            if (!ok) return Error(ErrorCode::InvalidConfiguration, "input '" + d.key + "' has an unknown option", "inputs");
            break;
        }
        case InputType::Session:
            if (!v.is_object()) return wrong();
            break;
        case InputType::DateTime:
            if (!v.is_number_integer()) return wrong();
            break;
    }
    return {};
}
}  // namespace

Result<void> InputRegistry::set_overrides(const Json& overrides) {
    if (overrides.is_null()) {
        overrides_ = Json::object();
        return {};
    }
    if (!overrides.is_object()) return Error(ErrorCode::InvalidConfiguration, "input overrides must be a JSON object", "inputs");
    overrides_ = overrides;
    return {};
}

Result<const InputDef*> InputRegistry::declare(InputDef def) {
    if (!valid_key(def.key)) return Error(ErrorCode::InvalidArgument, "invalid input key '" + def.key + "'", "inputs");
    for (const auto& d : defs_)
        if (d.key == def.key) return Error(ErrorCode::InvalidConfiguration, "duplicate input key '" + def.key + "'", "inputs");
    if (def.group.empty()) def.group = group_;
    TRADING_TRY(check_value(def, def.default_value));
    def.value = def.default_value;
    if (overrides_.contains(def.key)) {
        const Json& v = overrides_[def.key];
        TRADING_TRY(check_value(def, v));
        def.value = v;
    }
    defs_.push_back(std::move(def));
    return &defs_.back();
}

Result<void> InputRegistry::finish() const {
    for (auto it = overrides_.begin(); it != overrides_.end(); ++it) {
        bool found = false;
        for (const auto& d : defs_) found = found || d.key == it.key();
        if (!found) return Error(ErrorCode::InvalidConfiguration, "unknown input key '" + it.key() + "'", "inputs");
    }
    return {};
}

Json InputRegistry::schema_json() const {
    Json arr = Json::array();
    for (const auto& d : defs_) {
        Json j;
        j["key"] = d.key;
        j["label"] = d.label;
        j["type"] = std::string(to_string(d.type));
        j["default"] = d.default_value;
        j["value"] = d.value;
        if (!d.group.empty()) j["group"] = d.group;
        if (!d.tooltip.empty()) j["tooltip"] = d.tooltip;
        if (!d.inline_id.empty()) j["inline"] = d.inline_id;
        if (d.min.has_value()) j["min"] = d.min.value();
        if (d.max.has_value()) j["max"] = d.max.value();
        if (d.step.has_value()) j["step"] = d.step.value();
        if (!d.options.empty()) {
            Json opts = Json::array();
            for (const auto& o : d.options) opts.push_back({{"key", o.key}, {"label", o.label}});
            j["options"] = opts;
        }
        arr.push_back(j);
    }
    return arr;
}

void InputRegistry::clear() {
    defs_.clear();
    overrides_ = Json::object();
    group_.clear();
}

}  // namespace trading
