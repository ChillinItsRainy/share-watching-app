// SPDX-License-Identifier: Apache-2.0
#include <cctype>

#include "trading/time/session.hpp"

namespace trading::time {

namespace {
const char* kDayNames[7] = {"Mon", "Tue", "Wed", "Thu", "Fri", "Sat", "Sun"};

Result<int> parse_hhmm(const std::string& s) {
    if (s.size() != 4) return Error(ErrorCode::InvalidArgument, "session time must be HHMM: '" + s + "'", "session");
    for (char c : s)
        if (!std::isdigit(static_cast<unsigned char>(c)))
            return Error(ErrorCode::InvalidArgument, "session time must be HHMM: '" + s + "'", "session");
    const int h = (s[0] - '0') * 10 + (s[1] - '0');
    const int m = (s[2] - '0') * 10 + (s[3] - '0');
    if (h > 24 || m > 59 || (h == 24 && m != 0))
        return Error(ErrorCode::InvalidArgument, "session time out of range: '" + s + "'", "session");
    return h * 60 + m;
}

std::string fmt_hhmm(int minutes) {
    char b[8];
    std::snprintf(b, sizeof b, "%02d%02d", minutes / 60, minutes % 60);
    return b;
}
}  // namespace

Result<void> SessionSpec::validate() const {
    int prev_end = -1;
    for (const auto& s : segments) {
        if (s.start_minute < 0 || s.start_minute >= 1440 || s.end_minute <= s.start_minute || s.end_minute > 1440)
            return Error(ErrorCode::InvalidArgument, "invalid session segment", "session");
        if (s.start_minute < prev_end)
            return Error(ErrorCode::InvalidArgument, "session segments must be ascending and non-overlapping", "session");
        prev_end = s.end_minute;
    }
    return {};
}

Result<SessionSpec> SessionSpec::from_json(const Json& j) {
    if (!j.is_object()) return Error(ErrorCode::InvalidConfiguration, "session must be an object", "session");
    SessionSpec s;
    s.zone = j.value("zone", std::string("UTC"));
    s.day_mask = 0;
    if (j.contains("days")) {
        for (const auto& d : j["days"]) {
            if (!d.is_string()) return Error(ErrorCode::InvalidConfiguration, "session day must be a string", "session");
            bool found = false;
            for (int k = 0; k < 7; ++k)
                if (d.get<std::string>() == kDayNames[k]) {
                    s.day_mask |= std::uint8_t(1u << k);
                    found = true;
                }
            if (!found) return Error(ErrorCode::InvalidConfiguration, "unknown session day", "session");
        }
    } else {
        s.day_mask = 0x1F;
    }
    if (j.contains("segments")) {
        for (const auto& seg : j["segments"]) {
            if (!seg.is_array() || seg.size() != 2)
                return Error(ErrorCode::InvalidConfiguration, "session segment must be [start, end]", "session");
            TRADING_TRY_ASSIGN(a, parse_hhmm(seg[0].get<std::string>()));
            TRADING_TRY_ASSIGN(b, parse_hhmm(seg[1].get<std::string>()));
            s.segments.push_back({a, b});
        }
    }
    TRADING_TRY(s.validate());
    return s;
}

Json SessionSpec::to_json() const {
    Json j;
    j["zone"] = zone;
    Json segs = Json::array();
    for (const auto& s : segments) segs.push_back(Json::array({fmt_hhmm(s.start_minute), fmt_hhmm(s.end_minute)}));
    j["segments"] = segs;
    Json days = Json::array();
    for (int k = 0; k < 7; ++k)
        if (day_mask & (1u << k)) days.push_back(kDayNames[k]);
    j["days"] = days;
    return j;
}

SessionSpec SessionSpec::all_day_utc() {
    SessionSpec s;
    s.zone = "UTC";
    s.segments = {{0, 1440}};
    s.day_mask = 0x7F;
    return s;
}

SessionCalendar::SessionCalendar(std::shared_ptr<const TimeZone> zone, SessionSpec spec)
    : zone_(std::move(zone)), spec_(std::move(spec)) {}

std::int64_t SessionCalendar::local_day(Timestamp t) const {
    if (!zone_) return floor_div(t, 86400000);
    return floor_div(zone_->utc_to_local(t), 86400000);
}

std::optional<SessionInstance> SessionCalendar::make(std::int64_t day, int seg) const {
    if (!(spec_.day_mask & (1u << weekday_from_days(day)))) return std::nullopt;
    const auto& s = spec_.segments[static_cast<std::size_t>(seg)];
    SessionInstance inst;
    inst.start = zone_->local_to_utc(day * 86400000 + std::int64_t(s.start_minute) * 60000);
    inst.end = zone_->local_to_utc(day * 86400000 + std::int64_t(s.end_minute) * 60000);
    inst.trading_day = day;
    inst.segment = seg;
    return inst;
}

std::optional<SessionInstance> SessionCalendar::instance_at(Timestamp t) const {
    if (!valid()) return std::nullopt;
    const std::int64_t day = local_day(t);
    for (std::int64_t d = day; d >= day - 1; --d) {
        for (int k = 0; k < static_cast<int>(spec_.segments.size()); ++k) {
            auto inst = make(d, k);
            if (inst && inst->start <= t && t < inst->end) return inst;
        }
    }
    return std::nullopt;
}

std::optional<SessionInstance> SessionCalendar::next_start_at_or_after(Timestamp t) const {
    if (!valid()) return std::nullopt;
    const std::int64_t day = local_day(t);
    for (std::int64_t d = day - 1; d <= day + 14; ++d) {
        for (int k = 0; k < static_cast<int>(spec_.segments.size()); ++k) {
            auto inst = make(d, k);
            if (inst && inst->start >= t) return inst;
        }
    }
    return std::nullopt;
}

}  // namespace trading::time
