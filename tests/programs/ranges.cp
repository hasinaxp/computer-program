// a..b: up when a <= b, down when a > b, end excluded; any integer bounds
enum color { RED, GREEN, BLUE }
void show(int & lo, const int hi) { for (let i in lo..hi) print(i, " "); println() }
int main()
{
    for (let i in 0..5) print(i, " "); println()
    for (let i in 5..0) print(i, " "); println()
    for (let i in 3..3) print(i, " "); println("(none)")
    int a = 2, b = -3
    for (let i in a..b) print(i, " "); println()
    for (let i in b..a) print(i, " "); println()
    char c = 'a', d = 'e'
    for (let i in d..c) print(i, " "); println()
    uint u = 4
    byte z = 1
    for (let i in u..z) print(i, " "); println()
    const int k = 3
    for (let i in k..-k) print(i, " "); println()
    for (let i in BLUE..RED) print(i, " "); println()
    int x = 7
    show(x, 4)
    let n = 0
    for (let i in 10..0) { if (i == 7) continue; if (i == 3) break; n += i }
    println(n)
    return 0
}
