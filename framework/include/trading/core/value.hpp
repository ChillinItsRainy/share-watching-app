// SPDX-License-Identifier: Apache-2.0
// NTF core: Value<T> missing-value wrapper (NTF spec §4.2).
#pragma once

#include <cmath>
#include <optional>
#include <type_traits>

namespace trading {

template <class T>
class Value {
public:
    Value() noexcept = default;

    static Value of(T v) {
        Value out;
        if constexpr (std::is_floating_point_v<T>) {
            if (!std::isfinite(v)) return out;
        }
        out.value_ = std::move(v);
        return out;
    }
    static Value missing() noexcept { return Value(); }

    bool has_value() const noexcept { return value_.has_value(); }
    explicit operator bool() const noexcept = delete;  // use has_value()/is_true()
    const T* get_if() const noexcept { return value_ ? &*value_ : nullptr; }
    const T& value() const { return value_.value(); }
    T value_or(T fallback) const { return value_ ? *value_ : fallback; }

    bool is_true() const noexcept
        requires std::is_same_v<T, bool>
    {
        return value_.has_value() && *value_;
    }

    friend bool operator==(const Value&, const Value&) = default;

private:
    std::optional<T> value_;
};

// Convenience: wrap a double, mapping NaN/inf to missing.
inline Value<double> value_from_double(double v) { return Value<double>::of(v); }
inline double to_nan(const Value<double>& v) { return v.has_value() ? v.value() : std::nan(""); }

}  // namespace trading
