// SPDX-License-Identifier: Apache-2.0
// NTF time: IANA time zones loaded from the bundled tzdata (TZif files), NTF spec §2.1/§9.5.
#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "trading/core/ids.hpp"
#include "trading/core/result.hpp"

namespace trading::time {

class TimeZone {
public:
    struct Transition {
        Timestamp at_utc_ms;     // first instant using this offset
        std::int32_t offset_s;   // UTC offset in seconds
        bool dst;
    };

    // Parse a TZif (v1/v2/v3/v4) file image. Transitions beyond the table are generated from the
    // POSIX TZ footer up to year 2200.
    static Result<std::shared_ptr<const TimeZone>> from_tzif(std::string name, const std::string& bytes);
    static std::shared_ptr<const TimeZone> utc();
    static std::shared_ptr<const TimeZone> fixed(std::string name, std::int32_t offset_s);

    const std::string& name() const noexcept { return name_; }
    std::int32_t offset_seconds(Timestamp utc_ms) const;
    bool is_dst(Timestamp utc_ms) const;
    // Local wall-clock milliseconds (epoch-based) to UTC. Times in a spring-forward gap are moved
    // forward by the gap; ambiguous times resolve to the earlier instant.
    Timestamp local_to_utc(std::int64_t local_ms) const;
    std::int64_t utc_to_local(Timestamp utc_ms) const { return utc_ms + std::int64_t(offset_seconds(utc_ms)) * 1000; }

private:
    std::string name_;
    std::int32_t initial_offset_s_{0};
    std::vector<Transition> transitions_;  // ascending
    const Transition* find(Timestamp utc_ms) const;
    friend class TzParser;
};

class TzDatabase {
public:
    explicit TzDatabase(std::string directory);
    const std::string& directory() const noexcept { return dir_; }
    Result<std::shared_ptr<const TimeZone>> get(const std::string& name) const;
    bool available() const;  // directory holds at least America/New_York

private:
    std::string dir_;
    mutable std::mutex mutex_;
    mutable std::map<std::string, std::shared_ptr<const TimeZone>> cache_;
};

// Civil-date helpers (proleptic Gregorian, days since 1970-01-01).
std::int64_t days_from_civil(int y, unsigned m, unsigned d) noexcept;
void civil_from_days(std::int64_t z, int& y, unsigned& m, unsigned& d) noexcept;
int weekday_from_days(std::int64_t z) noexcept;  // 0 = Monday ... 6 = Sunday
std::int64_t floor_div(std::int64_t a, std::int64_t b) noexcept;
std::string format_iso_utc(Timestamp utc_ms);

}  // namespace trading::time
