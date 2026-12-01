// tagged unions: enums whose members carry values, match, and `?`

enum shape { circle(float r), rect(float w, float h), tri(float b, float h), empty }

area(shape s) => match (s)
{
    circle(r)  => 3.0 * r * r
    rect(w, h) => w * h
    tri(b, h)  => b * h / 2.0
    empty      => 0.0
}

template<T> enum result { ok(T value), err(char * msg) }
template<T> enum option { some(T value), none }

result<int> parse_digit(char c)
{
    if (c < '0' || c > '9') return err("not a digit")
    return ok((int)c - '0')
}

result<int> two_digits(char * s)           // `?`: the error goes straight back
{
    defer println("  (two_digits done)")
    int a = parse_digit(s[0])?
    int b = parse_digit(s[1])?
    return ok(a * 10 + b)
}

result<float> ratio(char * s)              // `?` turns result<int>'s err into result<float>'s
{
    int n = two_digits(s)?
    return ok((float)n / 4.0)
}

option<int> find(int * a, int n, int x)
{
    for (let i in 0..n) if (a[i] == x) return some(i)
    return none
}

void grow(shape & s)                       // bindings are references into the value
{
    match (s)
    {
        circle(r)  => r *= 2.0
        rect(w, h) => { w += 1.0; h += 1.0 }
        else       => {}
    }
}

describe(result<int> r) => match (r) { ok(v) => v, err(m) => -1 }

int main()
{
    shape shapes[4] = {circle(1.0), rect(2.0, 3.0), tri(4.0, 5.0), empty}
    for (let s in shapes) println(area(s))
    shape c = circle(1.5)
    grow(c)
    shape r = rect(1.0, 1.0)
    grow(r)
    println(area(c), area(r))

    println(describe(two_digits("42")), describe(two_digits("4x")))
    match (ratio("10"))
    {
        ok(v)  => println(f"ratio {v}")
        err(m) => println(f"error: {m}")
    }
    match (ratio("x1"))
    {
        ok(v)  => println(f"ratio {v}")
        err(m) => println(f"error: {m}")
    }
    int xs[4] = {5, 8, 13, 21}
    let at = find(xs, 4, 13)
    println(match (at) { some(i) => i, none => -1 }, match (find(xs, 4, 7)) { some(i) => i, else => -1 })
    return 0
}
