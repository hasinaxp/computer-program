float half(float x) => x / 2.0
float mix(float a, int k, float b) => a * k + b
float, float pair(float a) { return a + 1.0, a - 1.0 }
float g = 1.5

void show(char * label, float v) { println(f"{label} = {v:.6}") }

int main()
{
    float zero = 0.0
    float nan = zero / zero
    float inf = 1.0 / zero
    float nz = -zero
    println(f"{nan == nan} {nan != nan} {nan < 1.0} {nan > 1.0} {nan <= nan} {nan >= nan} {1.0 < nan}")
    println(f"{inf > 1e300} {-inf < -1e300} {(int)inf} {(int)nan} {(int)-2.9} {(int)2.9}")
    println(f"{1.0 / nz < 0.0} {nz == zero} {!nz} {!nan} {!1.0}")
    if (nan) println("nan is truthy")
    if (!zero) println("zero is falsy")

    float acc = 0.0
    float step = 0.25
    for (let i = 0; i < 100; i++)
    {
        acc += step * i
        acc -= half(acc) * 0.01
        if (acc > 50.0) acc = acc - 10.0
    }
    show("acc", acc)

    float x = 3.0
    float y = x
    x = x * 2.0
    show("x", x)
    show("y", y)
    x = -x
    show("neg", x)
    show("mix", mix(1.5, 3, -0.25))
    let p, q = pair(x)
    show("p", p)
    show("q", q)
    g = g * 3.0 + acc
    show("g", g)

    float arr[5] = {1.0, 2.0, 3.0, 4.0, 5.0}
    float sum = 0.0
    for (let& v in arr) { v = v * v; sum += v }
    show("sum", sum)
    show("arr4", arr[4])

    float t = sum > 50.0 ? sum : -1.0
    show("t", t)
    int n = 7
    float r = (float)n / 2.0 + n
    show("r", r)
    show("u2f", (float)18446744073709551615u)
    println((int)(r * 100.0))
    float m = 1.0
    m *= 3
    m /= 4
    show("m", m)
    let big = 1e308 * 10.0
    println(f"{big > 1e308}")
    return 0
}
