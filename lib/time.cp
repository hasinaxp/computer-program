// ============================================================================
//  time.cp - dates, clocks and timers
//
//      include "time"
//
//  wall clock time is UTC (there is no timezone database here). the calendar
//  math is howard hinnant's classic days<->civil algorithm, in plain .cp.
//  works on both targets: linux uses clock_gettime, windows is translated to
//  GetSystemTimeAsFileTime / GetTickCount64 by the compiler's syscall shim.
// ============================================================================

include "std"

// ---- clocks -------------------------------------------------------------------

int time_unix()      // seconds since 1970-01-01 UTC
{
    int ts[2]
    syscall(228, 0, ts)          // clock_gettime(CLOCK_REALTIME)
    return ts[0]
}

int time_unix_ms()
{
    int ts[2]
    syscall(228, 0, ts)
    return ts[0] * 1000 + ts[1] / 1000000
}

int time_ns()        // monotonic nanoseconds (for measuring, not for dates)
{
    int ts[2]
    syscall(228, 1, ts)          // clock_gettime(CLOCK_MONOTONIC)
    return ts[0] * 1000000000 + ts[1]
}

// ---- calendar -----------------------------------------------------------------

struct datetime_t
{
    int year
    int month    // 1..12
    int day      // 1..31
    int hour
    int minute
    int second
}

// days since epoch -> (year, month, day)
int, int, int __civil_from_days(int z)
{
    z += 719468
    let era = (z >= 0 ? z : z - 146096) / 146097
    let doe = z - era * 146097
    let yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365
    let y   = yoe + era * 400
    let doy = doe - (365 * yoe + yoe / 4 - yoe / 100)
    let mp  = (5 * doy + 2) / 153
    let d   = doy - (153 * mp + 2) / 5 + 1
    let m   = mp + (mp < 10 ? 3 : -9)
    return y + (m <= 2 ? 1 : 0), m, d
}

// (year, month, day) -> days since epoch
int __days_from_civil(int y, int m, int d)
{
    y -= m <= 2 ? 1 : 0
    let era = (y >= 0 ? y : y - 399) / 400
    let yoe = y - era * 400
    let doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1
    let doe = yoe * 365 + yoe / 4 - yoe / 100 + doy
    return era * 146097 + doe - 719468
}

datetime_t datetime_from_unix(int secs)
{
    let days = secs / 86400
    let rem  = secs % 86400
    let y, m, d = __civil_from_days(days)
    datetime_t dt = {y, m, d, rem / 3600, (rem % 3600) / 60, rem % 60}
    return dt
}

int unix_from_datetime(datetime_t & dt)
{
    // (parens keep the expression going across lines - newlines end statements)
    return (__days_from_civil(dt.year, dt.month, dt.day) * 86400
            + dt.hour * 3600 + dt.minute * 60 + dt.second)
}

datetime_t now_utc() => datetime_from_unix(time_unix())

char * to_str(datetime_t & dt)   // "2026-09-18 12:30:00" - f-strings use this
{
    return f"{dt.year}-{dt.month:02}-{dt.day:02} {dt.hour:02}:{dt.minute:02}:{dt.second:02}"
}

int day_of_week(int unix_secs)   // 0 = sunday ... 6 = saturday
{
    let d = (unix_secs / 86400 + 4) % 7
    return d < 0 ? d + 7 : d
}

char * weekday_name(int dow)
{
    switch (dow)
    {
        case 0: return "sunday"
        case 1: return "monday"
        case 2: return "tuesday"
        case 3: return "wednesday"
        case 4: return "thursday"
        case 5: return "friday"
        default: return "saturday"
    }
}

// ---- timers ---------------------------------------------------------------------

struct timer_t
{
    int start_ns
}

timer_t timer_start()
{
    timer_t t = {time_ns()}
    return t
}

int   elapsed_ns(timer_t & t) => time_ns() - t.start_ns
float elapsed_ms(timer_t & t) => (float)(time_ns() - t.start_ns) / 1000000.0
float elapsed_s(timer_t & t)  => (float)(time_ns() - t.start_ns) / 1000000000.0
void  restart(timer_t & t)    { t.start_ns = time_ns() }
