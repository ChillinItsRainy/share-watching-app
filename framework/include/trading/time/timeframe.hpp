// SPDX-License-Identifier: Apache-2.0
// NTF time: Timeframe (NTF spec §9.5). Canonical forms: 1s, 1m..., 1h..., 1D, 1W, 1M.
#pragma once

#include <cstdint>
#include <string>
#include <string_view>

#include "trading/core/ids.hpp"
#include "trading/core/result.hpp"

namespace trading {

struct Timeframe {
    enum class Unit : std::uint8_t { Second, Minute, Hour, Day, Week, Month };
    Unit unit{Unit::Day};
    std::int32_t count{1};

    static constexpr Timeframe seconds(std::int32_t n) { return {Unit::Second, n}; }
    static constexpr Timeframe minutes(std::int32_t n) { return {Unit::Minute, n}; }
    static constexpr Timeframe hours(std::int32_t n) { return {Unit::Hour, n}; }
    static constexpr Timeframe days(std::int32_t n) { return {Unit::Day, n}; }
    static constexpr Timeframe weeks(std::int32_t n) { return {Unit::Week, n}; }
    static constexpr Timeframe months(std::int32_t n) { return {Unit::Month, n}; }

    static Result<Timeframe> parse(std::string_view text);
    std::string to_string() const;
    // Nominal duration; calendar units use 1, 7 or 31 days per unit (NTF §9.8).
    std::int64_t nominal_ms() const;
    bool is_intraday() const { return unit == Unit::Second || unit == Unit::Minute || unit == Unit::Hour; }
    std::int64_t minutes_total() const;  // intraday only

    friend constexpr bool operator==(const Timeframe&, const Timeframe&) = default;
};

}  // namespace trading
