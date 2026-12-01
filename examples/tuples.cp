// tuples are first class anonymous structs: build them with (a, b), name
// their type (int, char*), access elements as ._0/._1, destructure with let.

(int, int) swap_pair((int, int) p)
{
    return (p._1, p._0)          // tuple literal
}

(int, float, char *) inspect(int x)
{
    return x, (float)x / 2.0, x % 2 == 0 ? "even" : "odd"   // multi-return
}

int main()
{
    let p = (3, 4)               // inferred: (int, int)
    println(f"p = ({p._0}, {p._1})")

    let q = swap_pair(p)         // tuples pass by value like any struct
    let a, b = q                 // destructure any tuple, not just calls
    println(f"swapped: {a}, {b}")

    (int, char *) tagged = (42, "answer")   // declared tuple type
    println(f"{tagged._1} = {tagged._0}")

    let n, half, parity = inspect(7)
    println(f"{n}: half {half:.1}, {parity}")

    (float, float) pt = (1.5, 2.5)          // tuples nest in normal code paths:
    let moved = (pt._0 + 1.0, pt._1 + 1.0)  // arrays, fields, params, returns
    println(f"moved to ({moved._0:.1}, {moved._1:.1})")
    return 0
}
