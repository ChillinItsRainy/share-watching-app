// SPDX-License-Identifier: Apache-2.0
// NTF core: Color (NTF spec §9.8 "Colors"). Packed as numeric 0xRRGGBBAA.
#pragma once

#include <cstdint>
#include <string>
#include <string_view>

#include "trading/core/result.hpp"

namespace trading {

struct Color {
    std::uint8_t r{0}, g{0}, b{0}, a{255};

    static constexpr Color rgb(std::uint8_t r, std::uint8_t g, std::uint8_t b) { return Color{r, g, b, 255}; }
    static constexpr Color rgba(std::uint8_t r, std::uint8_t g, std::uint8_t b, std::uint8_t a) {
        return Color{r, g, b, a};
    }
    static constexpr Color from_packed(std::uint32_t p) {
        return Color{static_cast<std::uint8_t>(p >> 24), static_cast<std::uint8_t>(p >> 16),
                     static_cast<std::uint8_t>(p >> 8), static_cast<std::uint8_t>(p)};
    }
    constexpr std::uint32_t packed() const {
        return (std::uint32_t(r) << 24) | (std::uint32_t(g) << 16) | (std::uint32_t(b) << 8) | std::uint32_t(a);
    }
    static Result<Color> from_hex(std::string_view hex);
    std::string to_hex() const;  // "#RRGGBBAA"

    // Transparency t in [0, 100], as in commercial scripting interfaces: alpha = round(255 * (100 - t) / 100).
    constexpr Color with_transparency(int t) const {
        if (t < 0) t = 0;
        if (t > 100) t = 100;
        Color c = *this;
        c.a = static_cast<std::uint8_t>((255 * (100 - t) + 50) / 100);
        return c;
    }
    constexpr Color with_alpha(std::uint8_t alpha) const { return Color{r, g, b, alpha}; }
    static Color lerp(Color a, Color b, double t);

    friend constexpr bool operator==(const Color&, const Color&) = default;
};

namespace colors {
inline constexpr Color red = Color::rgb(242, 54, 69);
inline constexpr Color green = Color::rgb(8, 153, 129);
inline constexpr Color blue = Color::rgb(41, 98, 255);
inline constexpr Color orange = Color::rgb(255, 152, 0);
inline constexpr Color yellow = Color::rgb(255, 235, 59);
inline constexpr Color purple = Color::rgb(156, 39, 176);
inline constexpr Color teal = Color::rgb(0, 137, 123);
inline constexpr Color aqua = Color::rgb(0, 188, 212);
inline constexpr Color fuchsia = Color::rgb(224, 64, 251);
inline constexpr Color gray = Color::rgb(120, 123, 134);
inline constexpr Color silver = Color::rgb(178, 181, 190);
inline constexpr Color white = Color::rgb(255, 255, 255);
inline constexpr Color black = Color::rgb(54, 60, 78);
inline constexpr Color lime = Color::rgb(0, 230, 118);
inline constexpr Color navy = Color::rgb(49, 27, 146);
inline constexpr Color maroon = Color::rgb(136, 14, 79);
inline constexpr Color olive = Color::rgb(128, 128, 0);
}  // namespace colors

}  // namespace trading
