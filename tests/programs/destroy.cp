// _on_destroy: values that clean up after themselves, exactly once

struct res { int id }
void _on_destroy(res & r) { println(f"  destroy {r.id}") }
make(int id) => res{id}

struct pair { res a; res b; int n }        // no _on_destroy of its own: its fields have one
struct plain { int x }                     // untouched by any of this

int peek(res & r) => r.id                  // by reference: nothing moves
void take(res r) { println(f"  took {r.id}") }   // by value: the callee destroys it
res pass(res r) => r                       // moved straight back out

int early(int k)
{
    res a = make(10)
    if (k > 0) return k                    // a is destroyed on this way out too
    res b = make(11)
    return peek(b)
}

int main()
{
    println("scope:")
    {
        res a = make(1)
        res b = make(2)                    // destroyed in reverse: 2, then 1
    }
    println("move:")
    {
        res a = make(3)
        let b = a                          // a hands its value to b: destroyed once
        take(b)                            // ... and b hands it to take
    }
    println("return:")
    println(early(1), early(0))
    println("assign:")
    {
        res a = make(5)
        a = make(6)                        // 5 is destroyed first
        res c = pass(make(7))
        println(c.id)
    }
    println("discarded:")
    make(8)                                // a temporary nobody keeps: destroyed right away
    println("fields:")
    {
        pair p = {make(20), make(21), 3}
        plain q = {1}
        println(p.n + q.x)
    }
    println("loop:")
    for (let i in 0..3)
    {
        res r = make(30 + i)
        if (i == 1) continue
        if (i == 2) break
    }
    println("conditional:")
    for (let i in 0..2)
    {
        res r = make(40 + i)
        if (i == 0) take(r)                // moved on one path: destroyed only on the other
    }
    println("array:")
    {
        res rs[3] = {make(50), make(51), make(52)}
    }
    println("end")
    return 0
}
