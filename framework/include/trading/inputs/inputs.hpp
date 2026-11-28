// SPDX-License-Identifier: Apache-2.0
// NTF inputs: typed input declarations and the input_overrides_json format (NTF spec §9.10).
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "trading/core/color.hpp"
#include "trading/core/json.hpp"
#include "trading/core/result.hpp"
#include "trading/core/value.hpp"
#include "trading/series/series.hpp"
#include "trading/time/session.hpp"
#include "trading/time/timeframe.hpp"

namespace trading {

enum class InputType : std::uint8_t { Bool, Int, Float, String, Source, Enum, Color, Timeframe, Session, DateTime };

struct InputOption {
    std::string key;
    std::string label;
};

struct InputDef {
    std::string key, label, group, tooltip, inline_id;
    InputType type{InputType::Int};
    Json default_value;
    Json value;  // resolved (default or override)
    Value<double> min, max, step;
    std::vector<InputOption> options;
};

std::string_view to_string(InputType t) noexcept;

// Input<T>: carries the resolved value and converts implicitly to it.
template <class T>
class Input {
public:
    Input() = default;
    Input(T v, std::string key) : value_(std::move(v)), key_(std::move(key)) {}
    operator const T&() const noexcept { return value_; }
    const T& value() const noexcept { return value_; }
    const std::string& key() const noexcept { return key_; }

private:
    T value_{};
    std::string key_;
};

// Ints convert to the std::int64_t lengths taken by ta functions.
template <>
class Input<int> {
public:
    Input() = default;
    Input(int v, std::string key) : value_(v), key_(std::move(key)) {}
    operator int() const noexcept { return value_; }
    operator std::int64_t() const noexcept { return value_; }
    int value() const noexcept { return value_; }
    const std::string& key() const noexcept { return key_; }

private:
    int value_{0};
    std::string key_;
};

class InputRegistry {
public:
    // Stores the overrides; unknown keys are reported by finish().
    Result<void> set_overrides(const Json& overrides);
    // Declares an input and resolves its value (override or default). Validates type and range.
    Result<const InputDef*> declare(InputDef def);
    // After define(): fails with InvalidConfiguration when an override names no declared input.
    Result<void> finish() const;
    Json schema_json() const;
    const std::vector<InputDef>& defs() const noexcept { return defs_; }
    void clear();
    void set_group(std::string g) { group_ = std::move(g); }
    const std::string& group() const noexcept { return group_; }

private:
    std::vector<InputDef> defs_;
    Json overrides_ = Json::object();
    std::string group_;
};

}  // namespace trading
