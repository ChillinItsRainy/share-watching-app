// SPDX-License-Identifier: Apache-2.0
// NTF §18.5 time acceptance: TZif loading, DST gaps/overlaps, sessions.
#include <catch_amalgamated.hpp>

#include "test_support.hpp"

using namespace trading;
using namespace trading::time;

namespace {
Timestamp utc(int y, unsigned mo, unsigned d, int h, int mi) {
    return (days_from_civil(y, mo, d) * 86400 + h * 3600 + mi * 60) * 1000LL;
}
std::int64_t local(int y, unsigned mo, unsigned d, int h, int mi) { return utc(y, mo, d, h, mi); }
}  // namespace

TEST_CASE("New York offsets across DST", "[tz]") {
    TzDatabase db(NTF_TEST_TZDATA);
    REQUIRE(db.available());
    auto ny = db.get("America/New_York");
    REQUIRE(ny);
    const auto& z = *ny.value();
    CHECK(z.offset_seconds(utc(2026, 1, 15, 12, 0)) == -5 * 3600);
    CHECK(z.offset_seconds(utc(2026, 7, 15, 12, 0)) == -4 * 3600);
    // 2026-03-08 02:00 EST springs forward to 03:00 EDT (07:00 UTC).
    CHECK(z.offset_seconds(utc(2026, 3, 8, 6, 59)) == -5 * 3600);
    CHECK(z.offset_seconds(utc(2026, 3, 8, 7, 0)) == -4 * 3600);
    // Far-future transitions come from the POSIX footer rule.
    CHECK(z.offset_seconds(utc(2090, 7, 1, 12, 0)) == -4 * 3600);
    // Local 02:30 does not exist: it moves forward to 03:30 EDT.
    CHECK(z.local_to_utc(local(2026, 3, 8, 2, 30)) == utc(2026, 3, 8, 7, 30));
    // Local 01:30 on 2026-11-01 is ambiguous: the earlier instant (EDT) wins.
    CHECK(z.local_to_utc(local(2026, 11, 1, 1, 30)) == utc(2026, 11, 1, 5, 30));
    CHECK(z.local_to_utc(local(2026, 7, 1, 9, 30)) == utc(2026, 7, 1, 13, 30));
}

TEST_CASE("London and Sydney zones load", "[tz]") {
    TzDatabase db(NTF_TEST_TZDATA);
    auto lon = db.get("Europe/London");
    REQUIRE(lon);
    CHECK(lon.value()->offset_seconds(utc(2026, 7, 1, 12, 0)) == 3600);
    CHECK(lon.value()->offset_seconds(utc(2026, 12, 1, 12, 0)) == 0);
    auto syd = db.get("Australia/Sydney");
    REQUIRE(syd);
    CHECK(syd.value()->offset_seconds(utc(2026, 1, 15, 0, 0)) == 11 * 3600);
    CHECK(syd.value()->offset_seconds(utc(2026, 7, 15, 0, 0)) == 10 * 3600);
}

TEST_CASE("US regular session instances", "[session]") {
    TzDatabase db(NTF_TEST_TZDATA);
    auto si = ntf_test::us_equity();
    SessionCalendar cal(db.get("America/New_York").value(), si.session_regular);
    // Wednesday 2026-07-01 10:00 EDT = 14:00 UTC.
    auto inst = cal.instance_at(utc(2026, 7, 1, 14, 0));
    REQUIRE(inst);
    CHECK(inst->start == utc(2026, 7, 1, 13, 30));
    CHECK(inst->end == utc(2026, 7, 1, 20, 0));
    CHECK_FALSE(cal.instance_at(utc(2026, 7, 1, 12, 0)));  // 08:00 premarket
    CHECK_FALSE(cal.instance_at(utc(2026, 7, 4, 14, 0)));  // Saturday
    SessionCalendar ext(db.get("America/New_York").value(), si.session_extended);
    auto e = ext.instance_at(utc(2026, 7, 1, 12, 0));
    REQUIRE(e);
    CHECK(e->start == utc(2026, 7, 1, 8, 0));  // 04:00 EDT
}

TEST_CASE("civil calendar helpers", "[time]") {
    CHECK(days_from_civil(1970, 1, 1) == 0);
    CHECK(weekday_from_days(0) == 3);  // Thursday
    int y;
    unsigned m, d;
    civil_from_days(days_from_civil(2024, 2, 29), y, m, d);
    CHECK((y == 2024 && m == 2 && d == 29));
    CHECK(format_iso_utc(utc(2026, 11, 27, 9, 5)) == "2026-11-27T09:05:00Z");
}
