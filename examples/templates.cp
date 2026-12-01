// templates on structs and functions, instantiated on demand from call sites.

template<T> struct stack_t
{
    T * items
    int count
    int cap
}

template<T> void push(stack_t<T> & s, T item)
{
    if (s.count == s.cap)
    {
        let new_cap = s.cap == 0 ? 8 : s.cap * 2
        let bigger = (T *) alloc(new_cap * sizeof(T))
        for (let i = 0; i < s.count; i++) bigger[i] = s.items[i]
        s.items = bigger
        s.cap = new_cap
    }
    s.items[s.count] = item
    s.count++
}

template<T> T pop(stack_t<T> & s)
{
    s.count--
    return s.items[s.count]
}

int main()
{
    stack_t<int> s = {0}
    for (let i = 1; i <= 5; i++) s.push(i * i)    // ufcs + template inference
    println(f"popped {s.pop()} then {s.pop()}, {s.count} left")

    stack_t<char *> words = {0}                   // same template, new type
    words.push("beta")
    words.push("alpha")
    println(words.pop())
    println(words.pop())

    // max/min from std are templates too - and uint is a built in type
    uint big = 18446744073709551615u
    println(f"max(3, 7) = {max(3, 7)}, min(2.5, 1.5) = {min(2.5, 1.5)}")
    println(f"largest uint = {big}")
    return 0
}
