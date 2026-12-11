// ============================================================================
//  time.cp - dates, clocks and timers                         import "time"
//
//      println(time.now_utc())                          // 2026-09-18 12:30:00
//      let t = time.timer_start()
//      work()
//      println(f"{t.elapsed_ms()} ms")                  // 12.5 ms
//
//  CLOCKS
//      time_unix() -> int                  wall clock: seconds since 1970 (UTC)
//      time_unix_ms() -> int               the same in milliseconds
//      time_ns() -> int                    monotonic nanoseconds: for measuring
//
//  DATES                                   datetime { year month day hour minute second }
//      now_utc() -> datetime               the current date and time; println(dt)
//      datetime_from_unix(secs)            unix seconds -> datetime
//      unix_from_datetime(dt) -> int       datetime -> unix seconds
//      day_of_week(secs) -> int            0 = sunday ... 6 = saturday
//      weekday_name(dow) -> char *         "sunday" ... (static: don't free)
//
//  TIMERS                                  timer: a stopwatch on the monotonic clock
//      timer_start() -> timer              started now
//      t.elapsed_ns() / elapsed_ms() / elapsed_s()     time since the start
//      t.restart()                         start again from now
//
//  NOTES
//      UTC only: no timezone database. sleep_ms and time_ms are in std.
//      the calendar math is howard hinnant's days <-> civil algorithm.
//      linux: clock_gettime. windows: GetSystemTimeAsFileTime / GetTickCount64.
// ============================================================================


// ---- clocks -------------------------------------------------------------------

int time_unix()      // seconds since 1970-01-01 UTC
{
    int ts[2]
    syscall(228, 0, ts)          // clock_gettime(CLOCK_REALTIME)
    return ts[0]
}

// milliseconds since 1970-01-01 UTC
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

// a UTC date and time: year, month 1-12, day 1-31, hour, minute, second
struct datetime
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

// unix seconds -> the UTC calendar date and time
datetime datetime_from_unix(int secs)
{
    let days = secs / 86400
    let rem  = secs % 86400
    let y, m, d = __civil_from_days(days)
    datetime dt = {y, m, d, rem / 3600, (rem % 3600) / 60, rem % 60}
    return dt
}

// the UTC calendar date and time -> unix seconds
int unix_from_datetime(datetime & dt)
{
    // (parens keep the expression going across lines - newlines end statements)
    return (__days_from_civil(dt.year, dt.month, dt.day) * 86400
            + dt.hour * 3600 + dt.minute * 60 + dt.second)
}

datetime now_utc() => datetime_from_unix(time_unix())   // the current date and time, UTC

char * __str__(datetime & dt)  // "2026-09-18 12:30:00" - print and f-strings use this
{
    return f"{dt.year}-{dt.month:02}-{dt.day:02} {dt.hour:02}:{dt.minute:02}:{dt.second:02}"
}

int day_of_week(int unix_secs)   // 0 = sunday ... 6 = saturday
{
    let d = (unix_secs / 86400 + 4) % 7
    return d < 0 ? d + 7 : d
}

// 0 (sunday) .. 6 -> "sunday" .. "saturday" (static: don't free)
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

// a stopwatch on the monotonic clock: timer_start(), then elapsed_ms(t)
struct timer
{
    int start_ns
}

// a timer started now
timer timer_start()
{
    timer t = {time_ns()}
    return t
}

int   elapsed_ns(timer & t) => time_ns() - t.start_ns   // nanoseconds since the timer started
float elapsed_ms(timer & t) => (float)(time_ns() - t.start_ns) / 1000000.0   // milliseconds since the timer started
float elapsed_s(timer & t)  => (float)(time_ns() - t.start_ns) / 1000000000.0   // seconds since the timer started
void  restart(timer & t)    { t.start_ns = time_ns() }   // start the timer again from now
