// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <cctype>
#include <cstdio>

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

Result<std::int64_t> parse_date(const std::string& s) {
    int y = 0;
    unsigned m = 0, d = 0;
    if (s.size() != 10 || std::sscanf(s.c_str(), "%d-%u-%u", &y, &m, &d) != 3 || m < 1 || m > 12 || d < 1 || d > 31)
        return Error(ErrorCode::InvalidConfiguration, "session date must be YYYY-MM-DD: '" + s + "'", "session");
    return days_from_civil(y, m, d);
}

std::string fmt_date(std::int64_t day) {
    int y = 0;
    unsigned m = 0, d = 0;
    civil_from_days(day, y, m, d);
    char b[16];
    std::snprintf(b, sizeof b, "%04d-%02u-%02u", y, m, d);
    return b;
}
}  // namespace

bool SessionSpec::is_closed_day(std::int64_t day) const { return std::binary_search(closed_days.begin(), closed_days.end(), day); }

int SessionSpec::close_minute_on(std::int64_t day) const {
    auto it = std::lower_bound(early_closes.begin(), early_closes.end(), std::pair<std::int64_t, int>{day, INT32_MIN});
    return it != early_closes.end() && it->first == day ? it->second : 1440;
}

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
    if (j.contains("holidays"))
        for (const auto& d : j["holidays"]) {
            if (!d.is_string()) return Error(ErrorCode::InvalidConfiguration, "session holiday must be a date string", "session");
            TRADING_TRY_ASSIGN(day, parse_date(d.get<std::string>()));
            s.closed_days.push_back(day);
        }
    if (j.contains("early_closes"))
        for (const auto& e : j["early_closes"]) {
            if (!e.is_array() || e.size() != 2 || !e[0].is_string() || !e[1].is_string())
                return Error(ErrorCode::InvalidConfiguration, "early close must be [date, HHMM]", "session");
            TRADING_TRY_ASSIGN(day, parse_date(e[0].get<std::string>()));
            TRADING_TRY_ASSIGN(minute, parse_hhmm(e[1].get<std::string>()));
            s.early_closes.push_back({day, minute});
        }
    std::sort(s.closed_days.begin(), s.closed_days.end());
    s.closed_days.erase(std::unique(s.closed_days.begin(), s.closed_days.end()), s.closed_days.end());
    std::sort(s.early_closes.begin(), s.early_closes.end());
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
    if (!closed_days.empty()) {
        Json h = Json::array();
        for (const auto d : closed_days) h.push_back(fmt_date(d));
        j["holidays"] = h;
    }
    if (!early_closes.empty()) {
        Json e = Json::array();
        for (const auto& [d, m] : early_closes) e.push_back(Json::array({fmt_date(d), fmt_hhmm(m)}));
        j["early_closes"] = e;
    }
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
    if (spec_.is_closed_day(day)) return std::nullopt;  // exchange holiday
    const auto& s = spec_.segments[static_cast<std::size_t>(seg)];
    const int end_minute = std::min(s.end_minute, spec_.close_minute_on(day));  // early close
    if (end_minute <= s.start_minute) return std::nullopt;
    SessionInstance inst;
    inst.start = zone_->local_to_utc(day * 86400000 + std::int64_t(s.start_minute) * 60000);
    inst.end = zone_->local_to_utc(day * 86400000 + std::int64_t(end_minute) * 60000);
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
