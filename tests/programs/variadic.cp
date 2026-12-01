// variadic functions (...args) and the core builtins
import "process"

struct pt_t { int x; int y }
char * to_str(pt_t & p) => f"({p.x}, {p.y})"

int sum(...nums)                      // one type: args.values is a real array
{
    int s = 0
    for (let i in 0..nums.len) s += nums.values[i]
    return s
}

void describe(char * label, ...args)  // mixed types: unrolled per argument
{
    println(label, args.len)
    for (let v in args) println("  ", v)
}

float avg(float first, ...rest)
{
    float s = first
    for (let v in rest) s += v
    return s / (rest.len + 1)
}

int count_up(...xs)
{
    int n = 0
    for (let v in xs) { if (v < 0) continue; if (v > 100) break; n++ }
    return n
}

void bump(...xs) { for (let& v in xs) v++ ; println(xs.values[0]) }   // v aliases the copy

int main()
{
    println(sum(1, 2, 3, 4), sum(), sum(7))     // 10 0 7
    pt_t q = {4, 5}
    describe("mixed", 1, 2.5, "three", 'c', true, q)
    println(avg(1.0, 2, 3.5))                   // 2.166667
    println(count_up(5, -1, 7, 200, 9))         // 2
    bump(41)                                  // 42

    // python style print
    pt_t p = {1, 2}
    println("p =", p, "n =", 3, 4.5, true)
    println()
    println<1>("to stdout", 1)
    println<2>("to stderr", 2)

    // raw writes
    write("raw ")
    write("bytes\n", 6)
    write<1>("fd one\n")
    bytes<4> tag = "abcd"
    write(tag, 4)
    write("\n")
    flush()

    // min / max: numbers, any count, mixed types
    println(max(3, 9, 4), min(3, 9, 4), max(1, 2.5), min('b', 'a'), max(5u, 7u))
    println(max(-1, -5), min(2.5, -0.5, 1))

    // files, fopen style
    int fd = open("build/variadic_tmp.txt", "w")
    write<fd>("line 1\n")
    close(fd)
    fd = open("build/variadic_tmp.txt", "a")
    write<fd>("line 2\n")
    close(fd)
    println(read_file("build/variadic_tmp.txt"))
    println(open("build/no/such/file", "r"), open("x", "q"))   // error: not found, error: invalid

    char * mem = allocate(16)
    mem[0] = 'x'
    println(mem)
    free(mem)

    uint t0 = now()
    println(t0 > 1700000000000000000u)          // true: after 2023

    // processes
    println(process.id() > 0)
    int child = process.spawn("sh", "-c", "exit 3")
    println(child > 0, process.wait(child))     // true 3
    child = process.spawn("echo", "hello", "from", "echo")
    println(process.wait(child))                // 0
    child = process.spawn("sleep", "5")
    println(process.terminate(child), process.wait(child))   // 0 143
    println(!process.wait(child))               // true: already reaped
    println(process.spawn("/no/such/program"))  // error: not found - it never started
    process_exit(0)
    println("not reached")
    return 1
}
