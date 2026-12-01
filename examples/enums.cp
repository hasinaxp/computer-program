// enums, for-in loops, default parameters, and f-string format specs.

enum weekday_t { monday, tuesday, wednesday, thursday, friday, saturday = 10, sunday }

char * describe(int day, char * suffix = "!")   // default parameter value
{
    switch (day)
    {
        case monday:   return concat("mondays are rough", suffix)
        case friday:   return concat("nearly there", suffix)
        case saturday:
        case sunday:   return concat("weekend", suffix)
        default:       return concat("midweek", suffix)
    }
}

int main()
{
    println(describe(monday))
    println(describe(friday, "!!!"))
    println(describe(sunday))
    println(f"saturday = {saturday}, sunday = {sunday}")

    // for-in over a range (half open: monday..friday is mon, tue, wed, thu)
    let total = 0
    for (let d in monday..friday) total += d
    println(f"sum mon..thu = {total}")

    // for-in over an array: the loop variable is a reference
    float temps[4] = {21.5, 23.0, 19.25, 22.75}
    for (let& t in temps) t *= 2.0
    for (let t in temps) putstr(f"{t:8.2}")   // width 8, 2 decimals
    println("")

    // more format specs
    println(f"[{123:6}] [{123:-6}] [{7:04}] [{3.14159:.3}] [{-42:06}]")
    let word = "computer"
    println(f"[{word:12}] [{word:.3}]")
    return 0
}
