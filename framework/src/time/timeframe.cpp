// SPDX-License-Identifier: Apache-2.0
#include <cctype>
#include <string>

#include "trading/time/timeframe.hpp"

namespace trading {

Result<Timeframe> Timeframe::parse(std::string_view text) {
    if (text.empty()) return Error(ErrorCode::InvalidTimeframe, "empty timeframe", "timeframe");
    std::size_t i = 0;
    std::int64_t n = 0;
    while (i < text.size() && std::isdigit(static_cast<unsigned char>(text[i]))) {
        n = n * 10 + (text[i] - '0');
        if (n > 100000) return Error(ErrorCode::InvalidTimeframe, "timeframe count too large", "timeframe");
        ++i;
    }
    if (i == 0) n = 1;
    if (n <= 0) return Error(ErrorCode::InvalidTimeframe, "timeframe count must be positive", "timeframe");
    std::string_view u = text.substr(i);
    Timeframe tf;
    tf.count = static_cast<std::int32_t>(n);
    if (u == "s" || u == "S") tf.unit = Unit::Second;
    else if (u == "m" || u == "min" || u.empty()) tf.unit = Unit::Minute;
    else if (u == "h" || u == "H" || u == "hr") tf.unit = Unit::Hour;
    else if (u == "D" || u == "d") tf.unit = Unit::Day;
    else if (u == "W" || u == "w") tf.unit = Unit::Week;
    else if (u == "M" || u == "mo") tf.unit = Unit::Month;
    else return Error(ErrorCode::InvalidTimeframe, "unknown timeframe unit in '" + std::string(text) + "'", "timeframe");
    return tf;
}

std::string Timeframe::to_string() const {
    const char* u = "D";
    switch (unit) {
        case Unit::Second: u = "s"; break;
        case Unit::Minute: u = "m"; break;
        case Unit::Hour: u = "h"; break;
        case Unit::Day: u = "D"; break;
        case Unit::Week: u = "W"; break;
        case Unit::Month: u = "M"; break;
    }
    return std::to_string(count) + u;
}

std::int64_t Timeframe::nominal_ms() const {
    constexpr std::int64_t s = 1000, m = 60 * s, h = 60 * m, d = 24 * h;
    switch (unit) {
        case Unit::Second: return count * s;
        case Unit::Minute: return count * m;
        case Unit::Hour: return count * h;
        case Unit::Day: return count * d;
        case Unit::Week: return count * 7 * d;
        case Unit::Month: return count * 31 * d;
    }
    return d;
}

std::int64_t Timeframe::minutes_total() const {
    switch (unit) {
        case Unit::Second: return 0;
        case Unit::Minute: return count;
        case Unit::Hour: return std::int64_t(count) * 60;
        default: return std::int64_t(count) * 1440;
    }
}

}  // namespace trading
