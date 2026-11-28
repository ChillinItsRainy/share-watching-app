// SPDX-License-Identifier: Apache-2.0
// NTF alerts: alert conditions and options (NTF spec §9.9).
#pragma once

#include <cstdint>
#include <string>

namespace trading::alerts {

enum class AlertSeverity : std::uint8_t { Info, Warning, Critical };
enum class AlertFrequency : std::uint8_t { OncePerBarClose, OncePerBar };

struct AlertOptions {
    AlertFrequency frequency{AlertFrequency::OncePerBarClose};
    AlertSeverity severity{AlertSeverity::Info};
    std::uint64_t cooldown_bars{0};
    bool once_per_session{false};
};

}  // namespace trading::alerts

namespace trading {
using alerts::AlertFrequency;
using alerts::AlertOptions;
using alerts::AlertSeverity;
}  // namespace trading
