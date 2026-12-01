// error handling: RESULT<T> / OPTION<T> / ERROR from std. plain c style code
// just uses the value (an error stops the program); handling is opt in.
import "process"
import "files"

RESULT<int> half(int x)
{
    if (x % 2) return ERR(INVALID)
    return OK(x / 2)
}
RESULT<int> quarter(int x) => OK(half(half(x)?)?)   // ?: an ERR goes straight back

OPTION<int> find(int * a, int n, int x)
{
    for (let i in 0..n) if (a[i] == x) return SOME(i)
    return NONE
}

RESULT<int> add(char * a, char * b) => OK(parse_int(a)? + parse_int(b)?)

int twice(int x) => x * 2

int main()
{
    // as plain values
    let n = parse_int(" 42 ")
    int m = half(12)
    println(n + 1, m, twice(parse_int("21")), parse_int("5") * 2 - 1, -parse_float("1.5"))
    int sum = 0
    sum += parse_int("3")
    println(sum, parse_int("4") == 4)

    // printing shows the value or the error
    println(half(4), half(3), quarter(8), quarter(6), parse_int("x1"), parse_int("99999999999999999999"))
    println(parse_int("-9223372036854775808"), parse_float("1e"), parse_float(".5"), parse_float("2.5e2 "))
    println(files.open("/no/such/file", "r"), files.open("x", "q"), process.spawn("/no/such/program"))

    // handling it
    println(or_else(half(3), -1), half(5).or_else(-2), unwrap(half(20)), half(3) ? "even" : "odd")
    RESULT<int> fd = files.open("/no/such/file", "r")
    if (!fd) println(f"open failed: {fd.error()}", fd.error() == NOT_FOUND, fd.error() == EXISTS)
    match (half(7))
    {
        OK(v)  => println(v)
        ERR(e) => println(f"failed: {e}")
    }
    bool t = true
    println(add("1", "2"), add("1", "z"), t ? -1 : 2, t ? +3 : (t ? 4 : 5))   // a? + b? vs ternaries
    int q = half(8)?                 // ? outside a RESULT function: an ERR stops the program
    println(q)

    // errors
    println(os_error(-2), os_error(-28), os_error(-999), message(OS(111)), OS(5) == OS(5), parse_int("4").error())

    // OPTION
    int xs[4] = {5, 8, 13, 21}
    println(find(xs, 4, 13), find(xs, 4, 7), find(xs, 4, 7).or_else(-1))
    int at = find(xs, 4, 21)
    println(at)

    half(4)                          // ignored, fine
    half(3)                          // ignored ERR: stops the program
    println("not reached")
    return 0
}
