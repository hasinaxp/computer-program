// the time package: unix time, calendar dates, weekdays, timers.

import "time"

int main()
{
    // a fixed timestamp keeps this output reproducible
    let stamp = 1789430400
    let d = time.datetime_from_unix(stamp)
    print(f"fixed date : {d}")                                // uses __str__(time.datetime_t)
    print(f"weekday    : {time.weekday_name(time.day_of_week(stamp))}")

    time.datetime_t launch = {2026, 9, 18, 12, 30, 0}
    let u = time.unix_from_datetime(launch)
    let back = time.datetime_from_unix(u)
    print(f"roundtrip  : {back}")

    let plausible = time.time_unix() > 1700000000                  // the real clock
    print(f"wall clock : {plausible}")

    let t = time.timer_start()
    sleep_ms(50)
    let ok = time.elapsed_ms(t) >= 40.0 && time.elapsed_ms(t) < 5000.0
    print(f"timer      : {ok}")
    return 0
}
