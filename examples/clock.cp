// the time package: unix time, calendar dates, weekdays, timers.

include "time"

int main()
{
    // a fixed timestamp keeps this output reproducible
    let stamp = 1789430400
    let d = datetime_from_unix(stamp)
    print(f"fixed date : {d}")                                // uses to_str(datetime_t)
    print(f"weekday    : {weekday_name(day_of_week(stamp))}")

    datetime_t launch = {2026, 9, 18, 12, 30, 0}
    let u = unix_from_datetime(launch)
    let back = datetime_from_unix(u)
    print(f"roundtrip  : {back}")

    let plausible = time_unix() > 1700000000                  // the real clock
    print(f"wall clock : {plausible}")

    let t = timer_start()
    sleep_ms(50)
    let ok = elapsed_ms(t) >= 40.0 && elapsed_ms(t) < 5000.0
    print(f"timer      : {ok}")
    return 0
}
