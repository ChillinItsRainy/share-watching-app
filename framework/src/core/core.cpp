// SPDX-License-Identifier: Apache-2.0
#include <cmath>
#include <cstdio>

#include "trading/core/color.hpp"
#include "trading/core/result.hpp"

namespace trading {

std::string_view to_string(ErrorCode code) noexcept {
    switch (code) {
        case ErrorCode::InvalidArgument: return "InvalidArgument";
        case ErrorCode::InvalidConfiguration: return "InvalidConfiguration";
        case ErrorCode::InvalidTimeframe: return "InvalidTimeframe";
        case ErrorCode::InvalidSymbol: return "InvalidSymbol";
        case ErrorCode::InsufficientHistory: return "InsufficientHistory";
        case ErrorCode::HistoryCapacity: return "HistoryCapacity";
        case ErrorCode::MissingValue: return "MissingValue";
        case ErrorCode::DataUnavailable: return "DataUnavailable";
        case ErrorCode::ProviderFailure: return "ProviderFailure";
        case ErrorCode::UnsupportedFeature: return "UnsupportedFeature";
        case ErrorCode::ResourceLimit: return "ResourceLimit";
        case ErrorCode::RuntimeFailure: return "RuntimeFailure";
        case ErrorCode::OrderRejected: return "OrderRejected";
        case ErrorCode::AbiMismatch: return "AbiMismatch";
        case ErrorCode::InternalError: return "InternalError";
    }
    return "InternalError";
}

ErrorCode error_code_from_int(std::int32_t value) noexcept {
    if (value >= 1 && value <= 15) return static_cast<ErrorCode>(value);
    return ErrorCode::InternalError;
}

std::string Error::describe() const {
    std::string s(to_string(code));
    if (!component.empty()) s += " [" + component + "]";
    if (!message.empty()) s += ": " + message;
    if (!context.empty()) s += " (" + context + ")";
    return s;
}

static int hex_digit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

Result<Color> Color::from_hex(std::string_view hex) {
    if (!hex.empty() && hex.front() == '#') hex.remove_prefix(1);
    if (hex.size() != 6 && hex.size() != 8)
        return Error(ErrorCode::InvalidArgument, "colour must be #RRGGBB or #RRGGBBAA", "color");
    std::uint8_t ch[4] = {0, 0, 0, 255};
    for (std::size_t i = 0; i < hex.size() / 2; ++i) {
        const int hi = hex_digit(hex[2 * i]);
        const int lo = hex_digit(hex[2 * i + 1]);
        if (hi < 0 || lo < 0) return Error(ErrorCode::InvalidArgument, "invalid hex digit in colour", "color");
        ch[i] = static_cast<std::uint8_t>(hi * 16 + lo);
    }
    return Color{ch[0], ch[1], ch[2], ch[3]};
}

std::string Color::to_hex() const {
    char buf[10];
    std::snprintf(buf, sizeof buf, "#%02X%02X%02X%02X", r, g, b, a);
    return buf;
}

Color Color::lerp(Color x, Color y, double t) {
    if (!(t >= 0)) t = 0;
    if (t > 1) t = 1;
    auto mix = [t](std::uint8_t p, std::uint8_t q) {
        return static_cast<std::uint8_t>(std::lround(p + (q - p) * t));
    };
    return Color{mix(x.r, y.r), mix(x.g, y.g), mix(x.b, y.b), mix(x.a, y.a)};
}

}  // namespace trading
