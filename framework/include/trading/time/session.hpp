// SPDX-License-Identifier: Apache-2.0
// NTF time: session specifications and calendars (NTF spec §9.5, §9.10 session JSON).
#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "trading/core/ids.hpp"
#include "trading/core/json.hpp"
#include "trading/core/result.hpp"
#include "trading/time/tz.hpp"

namespace trading::time {

struct SessionSegment {
    int start_minute{0};  // local minutes from midnight, [0, 1440)
    int end_minute{0};    // (start, 1440]; overnight segments are not supported in v1 of the profile
    friend bool operator==(const SessionSegment&, const SessionSegment&) = default;
};

struct SessionSpec {
    std::string zone{"UTC"};
    std::vector<SessionSegment> segments;
    std::uint8_t day_mask{0x1F};  // bit 0 = Monday ... bit 6 = Sunday
    // Exceptions to the weekly pattern, as local civil day numbers (days since 1970-01-01):
    // exchange holidays (no session) and early closes (every segment ends by that minute).
    // Kept sorted. JSON: "holidays": ["2026-12-25", ...], "early_closes": [["2026-12-24", "1300"], ...].
    std::vector<std::int64_t> closed_days;
    std::vector<std::pair<std::int64_t, int>> early_closes;
    bool empty() const { return segments.empty(); }
    bool is_closed_day(std::int64_t day) const;
    int close_minute_on(std::int64_t day) const;  // the early close minute, or 1440 when none
    Result<void> validate() const;
    // {"segments": [["0930","1600"]], "days": ["Mon",...], "zone": "America/New_York"}
    static Result<SessionSpec> from_json(const Json& j);
    Json to_json() const;
    static SessionSpec all_day_utc();
    friend bool operator==(const SessionSpec&, const SessionSpec&) = default;
};

struct SessionInstance {
    Timestamp start{0};       // UTC ms, inclusive
    Timestamp end{0};         // UTC ms, exclusive
    std::int64_t trading_day{0};  // local civil day number (days since epoch)
    int segment{0};
    friend bool operator==(const SessionInstance&, const SessionInstance&) = default;
};

class SessionCalendar {
public:
    SessionCalendar() = default;
    SessionCalendar(std::shared_ptr<const TimeZone> zone, SessionSpec spec);
    bool valid() const noexcept { return zone_ != nullptr && !spec_.empty(); }
    const SessionSpec& spec() const noexcept { return spec_; }
    const TimeZone* zone() const noexcept { return zone_.get(); }
    SessionCalendar with_spec(SessionSpec spec) const { return SessionCalendar(zone_, std::move(spec)); }

    // The session segment containing t (start <= t < end), if any.
    std::optional<SessionInstance> instance_at(Timestamp t) const;
    // The first segment whose start is >= t.
    std::optional<SessionInstance> next_start_at_or_after(Timestamp t) const;
    std::int64_t local_day(Timestamp t) const;

private:
    std::shared_ptr<const TimeZone> zone_;
    SessionSpec spec_;
    std::optional<SessionInstance> make(std::int64_t day, int seg) const;
};

}  // namespace trading::time
