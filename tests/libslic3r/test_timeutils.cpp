#include <catch2/catch_all.hpp>

#include <catch2/catch_test_macros.hpp>
#include "libslic3r/Time.hpp"
#include "libslic3r/Utils.hpp"

#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <boost/date_time/c_time.hpp>

#include <ctime>
#include <sstream>
#include <iomanip>
#include <locale>
#include <string>

static void test_time_fmt(Slic3r::Utils::TimeFormat fmt) {
    using namespace Slic3r::Utils;
    // A fixed mid-year time (2019-07-10 08:50:00 UTC) rather than the current one: local
    // time text can't tell apart the hour that repeats when daylight saving ends, so the
    // local round trip would fail during that hour.
    time_t t = 1562748600;

    std::string tstr = time2str(t, TimeZone::local, fmt);
    time_t parsedtime = str2time(tstr, TimeZone::local, fmt);
    REQUIRE(t == parsedtime);
    
    tstr = time2str(t, TimeZone::utc, fmt);
    parsedtime = str2time(tstr, TimeZone::utc, fmt);
    REQUIRE(t == parsedtime);
    
    parsedtime = str2time("not valid string", TimeZone::local, fmt);
    REQUIRE(parsedtime == time_t(-1));
    
    parsedtime = str2time("not valid string", TimeZone::utc, fmt);
    REQUIRE(parsedtime == time_t(-1));
}

TEST_CASE("ISO8601Z", "[Timeutils]") {
    test_time_fmt(Slic3r::Utils::TimeFormat::iso8601Z);
    
    std::string mydate = "20190710T085000Z";
    time_t t = Slic3r::Utils::parse_iso_utc_timestamp(mydate);
    std::string date = Slic3r::Utils::iso_utc_timestamp(t);
    
    REQUIRE(date == mydate);
}

TEST_CASE("Slic3r_UTC_Time_Format", "[Timeutils]") {
    using namespace Slic3r::Utils;
    test_time_fmt(TimeFormat::gcode);
    
    std::string mydate = "2019-07-10 at 08:50:00 UTC";
    time_t t = Slic3r::Utils::str2time(mydate, TimeZone::utc, TimeFormat::gcode);
    std::string date = Slic3r::Utils::utc_timestamp(t);
    
    REQUIRE(date == mydate);
}

TEST_CASE("A clock time reads as 24-hour, or as 12-hour with AM or PM", "[Timeutils]") {
    using Slic3r::format_clock_time;

    // 24-hour output is the unchanged default look.
    REQUIRE(format_clock_time(0, 5, false) == "00:05");
    REQUIRE(format_clock_time(13, 30, false) == "13:30");

    // 12-hour: midnight is 12 AM, noon is 12 PM.
    REQUIRE(format_clock_time(0, 5, true) == "12:05 AM");
    REQUIRE(format_clock_time(9, 0, true) == "09:00 AM");
    REQUIRE(format_clock_time(12, 0, true) == "12:00 PM");
    REQUIRE(format_clock_time(13, 30, true) == "01:30 PM");
}

// Copied from what Boost returns: on Windows it leaves the buffer it is given untouched.
static std::tm local_tm(std::time_t t)
{
    std::tm buffer{};
    return *boost::date_time::c_time::localtime(&t, &buffer);
}

// The instant at which the local clock reads the given date and time.
static std::time_t local_instant(int year, int month, int day, int hour, int minute)
{
    std::tm tm{};
    tm.tm_year  = year - 1900;
    tm.tm_mon   = month - 1;
    tm.tm_mday  = day;
    tm.tm_hour  = hour;
    tm.tm_min   = minute;
    tm.tm_isdst = -1;
    return std::mktime(&tm);
}

TEST_CASE("Print times keep the units that G-code readers parse", "[Timeutils]") {
    CHECK(Slic3r::get_time_dhms(0.5f) == "0.500000s");
    CHECK(Slic3r::get_time_dhms(59.f) == "59s");
    CHECK(Slic3r::get_time_dhms(60.f) == "1m 0s");
    CHECK(Slic3r::get_time_dhms(3723.f) == "1h 2m 3s");
    CHECK(Slic3r::get_time_dhms(86400.f) == "1d 0h 0m 0s");

    CHECK(Slic3r::get_bbl_time_dhms(3723.f) == "1h2m3s");
    CHECK(Slic3r::get_bbl_monitor_time_dhm(59.f) == "0m");
    CHECK(Slic3r::get_bbl_monitor_time_dhm(-120.f).empty());
}

TEST_CASE("Short print times round to full minutes from an hour on", "[Timeutils]") {
    CHECK(Slic3r::get_short_time_dhms(0.f) == "0s");
    CHECK(Slic3r::get_short_time_dhms(0.5f) == "<1s");
    CHECK(Slic3r::get_short_time_dhms(754.f) == "12m34s");
    CHECK(Slic3r::get_short_time_dhms(3600.f + 29.f) == "1h0m");
    CHECK(Slic3r::get_short_time_dhms(3600.f + 30.f) == "1h1m");
    CHECK(Slic3r::get_short_time_dhms(86400.f - 1.f) == "1d0h0m");
}

TEST_CASE("Print times take translated units", "[Timeutils]") {
    const Slic3r::TimeUnits units{"T", "Std", "min", "Sek"};
    CHECK(Slic3r::get_time_dhms(93784.f, units) == "1T 2Std 3min 4Sek");
    CHECK(Slic3r::get_bbl_time_dhms(184.f, units) == "3min4Sek");
    CHECK(Slic3r::get_short_time_dhms(0.5f, units) == "<1Sek");
    CHECK(Slic3r::get_bbl_monitor_time_dhm(0.f, units) == "0min");
}

TEST_CASE("The print end time follows the clock format and carries the days it is away", "[Timeutils]") {
    // Mid-July and New Year's Eve: no time zone changes its clocks in the days that follow, so the
    // expected times hold in whichever zone the test runs.
    const std::time_t now = local_instant(2026, 7, 15, 10, 0);

    // No time left, less than a second, or a negative estimate: no end time
    REQUIRE(Slic3r::get_bbl_monitor_end_time_dhm(0.f).empty());
    REQUIRE(Slic3r::get_bbl_monitor_end_time_dhm(0.f, true, now).empty());
    REQUIRE(Slic3r::get_bbl_monitor_end_time_dhm(0.5f, false, now).empty());
    REQUIRE(Slic3r::get_bbl_monitor_end_time_dhm(-600.f, false, now).empty());

    // 24-hour, with and without a day offset
    CHECK(Slic3r::get_bbl_monitor_end_time_dhm(3600.f, false, now) == "11:00");
    CHECK(Slic3r::get_bbl_monitor_end_time_dhm(15 * 3600.f, false, now) == "01:00 +1");
    CHECK(Slic3r::get_bbl_monitor_end_time_dhm(63 * 3600.f, false, now) == "01:00 +3");

    // 12-hour keeps the same offset after AM/PM
    CHECK(Slic3r::get_bbl_monitor_end_time_dhm(3600.f, true, now) == "11:00 AM");
    CHECK(Slic3r::get_bbl_monitor_end_time_dhm(15 * 3600.f, true, now) == "01:00 AM +1");

    // Past midnight into a new year
    const std::time_t new_years_eve = local_instant(2026, 12, 31, 23, 30);
    CHECK(Slic3r::get_bbl_monitor_end_time_dhm(3600.f, false, new_years_eve) == "00:30 +1");
}

TEST_CASE("The print end time is what the wall clock reads after a daylight saving change", "[Timeutils]") {
    // Minutes the local clock shows at `t`, counted from the start of its year.
    const auto clock_minutes = [](std::time_t t) {
        const std::tm tm = local_tm(t);
        return tm.tm_yday * 24 * 60 + tm.tm_hour * 60 + tm.tm_min;
    };

    // The hour of 2026 in which the local clock jumps; zones that keep one offset all year skip the test.
    const std::time_t year_start  = local_instant(2026, 1, 1, 0, 0);
    std::time_t       before_jump = -1;
    for (std::time_t t = year_start; t < year_start + 364 * 24 * 3600 && before_jump == -1; t += 3600)
        if (clock_minutes(t + 3600) - clock_minutes(t) != 60)
            before_jump = t;
    if (before_jump == -1)
        SKIP("The local time zone does not change its clocks");

    // Two hours later the clock does not read two hours more than now: it reads what the zone says then.
    const std::tm     end_tm     = local_tm(before_jump + 2 * 3600);
    const std::string wall_clock = Slic3r::format_clock_time(end_tm.tm_hour, end_tm.tm_min, false);
    CHECK_THAT(Slic3r::get_bbl_monitor_end_time_dhm(2 * 3600.f, false, before_jump), Catch::Matchers::StartsWith(wall_clock));
    CHECK(clock_minutes(before_jump + 2 * 3600) - clock_minutes(before_jump) != 120);
}
