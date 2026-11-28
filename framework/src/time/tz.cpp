// SPDX-License-Identifier: Apache-2.0
// TZif reader (RFC 8536) with POSIX TZ footer rules. Clean-room implementation.
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <fstream>
#include <sstream>

#include "trading/time/tz.hpp"

namespace trading::time {

std::int64_t floor_div(std::int64_t a, std::int64_t b) noexcept {
    std::int64_t q = a / b;
    if ((a % b != 0) && ((a < 0) != (b < 0))) --q;
    return q;
}

// Howard Hinnant's public-domain civil calendar algorithms (re-derived).
std::int64_t days_from_civil(int y, unsigned m, unsigned d) noexcept {
    y -= m <= 2;
    const std::int64_t era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(y - era * 400);
    const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + static_cast<std::int64_t>(doe) - 719468;
}

void civil_from_days(std::int64_t z, int& y, unsigned& m, unsigned& d) noexcept {
    z += 719468;
    const std::int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    const unsigned doe = static_cast<unsigned>(z - era * 146097);
    const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const std::int64_t yy = static_cast<std::int64_t>(yoe) + era * 400;
    const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const unsigned mp = (5 * doy + 2) / 153;
    d = doy - (153 * mp + 2) / 5 + 1;
    m = mp < 10 ? mp + 3 : mp - 9;
    y = static_cast<int>(yy + (m <= 2));
}

int weekday_from_days(std::int64_t z) noexcept {
    // 1970-01-01 was a Thursday (Monday = 0).
    std::int64_t w = (z + 3) % 7;
    if (w < 0) w += 7;
    return static_cast<int>(w);
}

std::string format_iso_utc(Timestamp utc_ms) {
    const std::int64_t day = floor_div(utc_ms, 86400000);
    std::int64_t rem = utc_ms - day * 86400000;
    int y;
    unsigned m, d;
    civil_from_days(day, y, m, d);
    const int hh = static_cast<int>(rem / 3600000);
    rem %= 3600000;
    const int mm = static_cast<int>(rem / 60000);
    rem %= 60000;
    const int ss = static_cast<int>(rem / 1000);
    char buf[40];
    std::snprintf(buf, sizeof buf, "%04d-%02u-%02uT%02d:%02d:%02dZ", y, m, d, hh, mm, ss);
    return buf;
}

namespace {

std::uint32_t be32(const unsigned char* p) {
    return (std::uint32_t(p[0]) << 24) | (std::uint32_t(p[1]) << 16) | (std::uint32_t(p[2]) << 8) | std::uint32_t(p[3]);
}
std::int64_t be64(const unsigned char* p) {
    std::uint64_t v = 0;
    for (int i = 0; i < 8; ++i) v = (v << 8) | p[i];
    return static_cast<std::int64_t>(v);
}

struct PosixRule {
    enum class Kind { Month, Julian1, Julian0 } kind{Kind::Month};
    int month{0}, week{0}, wday{0}, day{0};
    std::int32_t time_s{7200};
};

struct PosixTz {
    std::int32_t std_off{0};  // UTC offset, east positive
    bool has_dst{false};
    std::int32_t dst_off{0};
    PosixRule start, end;
};

class Cursor {
public:
    explicit Cursor(std::string_view s) : s_(s) {}
    bool eof() const { return i_ >= s_.size(); }
    char peek() const { return eof() ? '\0' : s_[i_]; }
    char get() { return eof() ? '\0' : s_[i_++]; }
    bool accept(char c) {
        if (peek() == c) {
            ++i_;
            return true;
        }
        return false;
    }

private:
    std::string_view s_;
    std::size_t i_{0};
};

bool parse_name(Cursor& c) {
    if (c.accept('<')) {
        while (!c.eof() && c.peek() != '>') c.get();
        return c.accept('>');
    }
    int n = 0;
    while (std::isalpha(static_cast<unsigned char>(c.peek()))) {
        c.get();
        ++n;
    }
    return n >= 3;
}

bool parse_hms(Cursor& c, std::int32_t& out) {  // [+-]h[h][:mm[:ss]]
    int sign = 1;
    if (c.accept('-')) sign = -1;
    else c.accept('+');
    int parts[3] = {0, 0, 0};
    for (int k = 0; k < 3; ++k) {
        if (k > 0 && !c.accept(':')) break;
        int v = 0, digits = 0;
        while (std::isdigit(static_cast<unsigned char>(c.peek()))) {
            v = v * 10 + (c.get() - '0');
            ++digits;
        }
        if (digits == 0) return false;
        parts[k] = v;
    }
    out = sign * (parts[0] * 3600 + parts[1] * 60 + parts[2]);
    return true;
}

bool parse_rule(Cursor& c, PosixRule& r) {
    if (c.accept('M')) {
        r.kind = PosixRule::Kind::Month;
        int vals[3] = {0, 0, 0};
        for (int k = 0; k < 3; ++k) {
            if (k > 0 && !c.accept('.')) return false;
            int v = 0, digits = 0;
            while (std::isdigit(static_cast<unsigned char>(c.peek()))) {
                v = v * 10 + (c.get() - '0');
                ++digits;
            }
            if (!digits) return false;
            vals[k] = v;
        }
        r.month = vals[0];
        r.week = vals[1];
        r.wday = vals[2];
    } else {
        r.kind = c.accept('J') ? PosixRule::Kind::Julian1 : PosixRule::Kind::Julian0;
        int v = 0, digits = 0;
        while (std::isdigit(static_cast<unsigned char>(c.peek()))) {
            v = v * 10 + (c.get() - '0');
            ++digits;
        }
        if (!digits) return false;
        r.day = v;
    }
    r.time_s = 7200;
    if (c.accept('/')) {
        if (!parse_hms(c, r.time_s)) return false;
    }
    return true;
}

bool parse_posix(std::string_view s, PosixTz& tz) {
    Cursor c(s);
    if (!parse_name(c)) return false;
    std::int32_t off = 0;
    if (!parse_hms(c, off)) return false;
    tz.std_off = -off;
    if (c.eof()) return true;
    if (!parse_name(c)) return false;
    tz.has_dst = true;
    tz.dst_off = tz.std_off + 3600;
    if (c.peek() != ',' && !c.eof()) {
        if (!parse_hms(c, off)) return false;
        tz.dst_off = -off;
    }
    if (!c.accept(',')) {
        // US default rules when omitted.
        tz.start = PosixRule{PosixRule::Kind::Month, 3, 2, 0, 0, 7200};
        tz.end = PosixRule{PosixRule::Kind::Month, 11, 1, 0, 0, 7200};
        return true;
    }
    if (!parse_rule(c, tz.start)) return false;
    if (!c.accept(',')) return false;
    return parse_rule(c, tz.end);
}

bool is_leap(int y) { return (y % 4 == 0 && y % 100 != 0) || y % 400 == 0; }
unsigned days_in_month(int y, unsigned m) {
    static const unsigned dm[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    return (m == 2 && is_leap(y)) ? 29 : dm[m - 1];
}

// Local-day number of the rule's date in year y.
std::int64_t rule_day(const PosixRule& r, int y) {
    switch (r.kind) {
        case PosixRule::Kind::Month: {
            const std::int64_t first = days_from_civil(y, static_cast<unsigned>(r.month), 1);
            const int wd_first_sun0 = (weekday_from_days(first) + 1) % 7;  // Sunday = 0
            int dom = 1 + ((r.wday - wd_first_sun0 + 7) % 7) + (r.week - 1) * 7;
            const int dim = static_cast<int>(days_in_month(y, static_cast<unsigned>(r.month)));
            while (dom > dim) dom -= 7;
            return first + dom - 1;
        }
        case PosixRule::Kind::Julian1: {  // 1..365, Feb 29 never counted
            int n = r.day;
            std::int64_t d = days_from_civil(y, 1, 1) + n - 1;
            if (is_leap(y) && n >= 60) ++d;
            return d;
        }
        case PosixRule::Kind::Julian0:
            return days_from_civil(y, 1, 1) + r.day;
    }
    return 0;
}

}  // namespace

class TzParser {
public:
    static Result<std::shared_ptr<const TimeZone>> parse(std::string name, const std::string& bytes) {
        const auto* p = reinterpret_cast<const unsigned char*>(bytes.data());
        const std::size_t n = bytes.size();
        auto bad = [&](const char* why) {
            return Error(ErrorCode::InvalidConfiguration, std::string("invalid TZif data for ") + name + ": " + why, "tz");
        };
        if (n < 44 || std::string_view(bytes.data(), 4) != "TZif") return bad("bad magic");
        const char version = static_cast<char>(p[4]);
        auto counts = [&](std::size_t off, std::uint32_t c[6]) {
            for (int k = 0; k < 6; ++k) c[k] = be32(p + off + 20 + 4 * k);
        };
        std::uint32_t c[6];
        counts(0, c);
        // isutcnt, isstdcnt, leapcnt, timecnt, typecnt, charcnt
        std::size_t off = 44;
        int time_size = 4;
        if (version >= '2') {
            const std::size_t v1len = std::size_t(c[3]) * 4 + c[3] + std::size_t(c[4]) * 6 + c[5] + std::size_t(c[2]) * 8 +
                                      c[1] + c[0];
            off = 44 + v1len;
            if (off + 44 > n || std::string_view(bytes.data() + off, 4) != "TZif") return bad("bad v2 header");
            counts(off, c);
            off += 44;
            time_size = 8;
        }
        const std::uint32_t timecnt = c[3], typecnt = c[4], charcnt = c[5], leapcnt = c[2], isstdcnt = c[1],
                            isutcnt = c[0];
        if (typecnt == 0) return bad("no local time types");
        const std::size_t need = std::size_t(timecnt) * time_size + timecnt + std::size_t(typecnt) * 6 + charcnt +
                                 std::size_t(leapcnt) * (time_size + 4) + isstdcnt + isutcnt;
        if (off + need > n) return bad("truncated");
        const unsigned char* times = p + off;
        const unsigned char* idx = times + std::size_t(timecnt) * time_size;
        const unsigned char* types = idx + timecnt;
        std::vector<std::pair<std::int32_t, bool>> ttinfo(typecnt);
        for (std::uint32_t k = 0; k < typecnt; ++k) {
            const unsigned char* t = types + 6 * k;
            ttinfo[k] = {static_cast<std::int32_t>(be32(t)), t[4] != 0};
        }
        auto tz = std::shared_ptr<TimeZone>(new TimeZone());
        tz->name_ = name;
        // Initial offset: the first non-DST type (RFC 8536 §3.2 recommends type 0).
        tz->initial_offset_s_ = ttinfo[0].first;
        for (std::uint32_t k = 0; k < timecnt; ++k) {
            const std::int64_t t = time_size == 8 ? be64(times + 8 * k)
                                                  : static_cast<std::int64_t>(static_cast<std::int32_t>(be32(times + 4 * k)));
            const unsigned ti = idx[k];
            if (ti >= typecnt) return bad("bad type index");
            tz->transitions_.push_back({t * 1000, ttinfo[ti].first, ttinfo[ti].second});
        }
        // Footer
        const std::size_t footer_off = off + need;
        std::string footer;
        if (version >= '2' && footer_off < n && p[footer_off] == '\n') {
            const auto end = bytes.find('\n', footer_off + 1);
            if (end != std::string::npos) footer = bytes.substr(footer_off + 1, end - footer_off - 1);
        }
        if (!footer.empty()) {
            PosixTz rule;
            if (parse_posix(footer, rule)) extend(*tz, rule);
        }
        return std::shared_ptr<const TimeZone>(tz);
    }

    static void extend(TimeZone& tz, const PosixTz& r) {
        const Timestamp last = tz.transitions_.empty() ? std::numeric_limits<Timestamp>::min() : tz.transitions_.back().at_utc_ms;
        if (!r.has_dst) {
            if (tz.transitions_.empty()) tz.initial_offset_s_ = r.std_off;
            else if (tz.transitions_.back().offset_s != r.std_off)
                tz.transitions_.push_back({last + 1, r.std_off, false});
            return;
        }
        int y0 = 1970;
        if (!tz.transitions_.empty()) {
            int y;
            unsigned m, d;
            civil_from_days(floor_div(last, 86400000), y, m, d);
            y0 = y;
        }
        for (int y = y0; y <= 2200; ++y) {
            const Timestamp s = (rule_day(r.start, y) * 86400 + r.start.time_s - r.std_off) * 1000LL;
            const Timestamp e = (rule_day(r.end, y) * 86400 + r.end.time_s - r.dst_off) * 1000LL;
            std::pair<Timestamp, TimeZone::Transition> items[2] = {{s, {s, r.dst_off, true}},
                                                                   {e, {e, r.std_off, false}}};
            if (e < s) std::swap(items[0], items[1]);  // southern hemisphere
            for (auto& it : items) {
                if (it.first > last) tz.transitions_.push_back(it.second);
            }
        }
    }
};

Result<std::shared_ptr<const TimeZone>> TimeZone::from_tzif(std::string name, const std::string& bytes) {
    return TzParser::parse(std::move(name), bytes);
}

std::shared_ptr<const TimeZone> TimeZone::utc() {
    static const std::shared_ptr<const TimeZone> z = fixed("UTC", 0);
    return z;
}

std::shared_ptr<const TimeZone> TimeZone::fixed(std::string name, std::int32_t offset_s) {
    auto tz = std::shared_ptr<TimeZone>(new TimeZone());
    tz->name_ = std::move(name);
    tz->initial_offset_s_ = offset_s;
    return tz;
}

const TimeZone::Transition* TimeZone::find(Timestamp utc_ms) const {
    if (transitions_.empty() || utc_ms < transitions_.front().at_utc_ms) return nullptr;
    auto it = std::upper_bound(transitions_.begin(), transitions_.end(), utc_ms,
                               [](Timestamp t, const Transition& tr) { return t < tr.at_utc_ms; });
    return &*(it - 1);
}

std::int32_t TimeZone::offset_seconds(Timestamp utc_ms) const {
    const auto* t = find(utc_ms);
    return t ? t->offset_s : initial_offset_s_;
}

bool TimeZone::is_dst(Timestamp utc_ms) const {
    const auto* t = find(utc_ms);
    return t ? t->dst : false;
}

Timestamp TimeZone::local_to_utc(std::int64_t local_ms) const {
    constexpr std::int64_t half_day = 12LL * 3600 * 1000;
    const std::int64_t oa = std::int64_t(offset_seconds(local_ms - half_day)) * 1000;
    const std::int64_t ob = std::int64_t(offset_seconds(local_ms + half_day)) * 1000;
    const Timestamp ta = local_ms - oa;
    const Timestamp tb = local_ms - ob;
    const bool va = std::int64_t(offset_seconds(ta)) * 1000 == oa;
    const bool vb = std::int64_t(offset_seconds(tb)) * 1000 == ob;
    if (va && vb) return std::min(ta, tb);
    if (va) return ta;
    if (vb) return tb;
    return ta;  // in a gap: move forward by the gap
}

TzDatabase::TzDatabase(std::string directory) : dir_(std::move(directory)) {}

Result<std::shared_ptr<const TimeZone>> TzDatabase::get(const std::string& name) const {
    if (name.empty() || name == "UTC" || name == "Etc/UTC" || name == "GMT") return TimeZone::utc();
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = cache_.find(name);
    if (it != cache_.end()) return it->second;
    if (name.find("..") != std::string::npos)
        return Error(ErrorCode::InvalidArgument, "invalid time zone name '" + name + "'", "tz");
    std::ifstream f(dir_ + "/" + name, std::ios::binary);
    if (!f) return Error(ErrorCode::InvalidConfiguration, "time zone '" + name + "' not found in " + dir_, "tz");
    std::ostringstream ss;
    ss << f.rdbuf();
    auto tz = TimeZone::from_tzif(name, ss.str());
    if (!tz) return std::move(tz).error();
    cache_[name] = tz.value();
    return tz.value();
}

bool TzDatabase::available() const {
    std::ifstream f(dir_ + "/America/New_York", std::ios::binary);
    return static_cast<bool>(f);
}

}  // namespace trading::time
