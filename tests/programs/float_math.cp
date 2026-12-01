from "math" import sin, cos, tan, atan, atan2, asin, acos, floor, ceil, round, exp, log, log10, pow, fmod

int main()
{
    float xs[12] = {-1e5, -7.5, -3.14159, -1.0, -0.5, -1e-10, 0.0, 0.3, 1.0, 2.5, 100.0, 123456.789}
    for (let i in 0..12)
    {
        let x = xs[i]
        println(f"{x:.12} {sin(x):.12} {cos(x):.12} {atan(x):.12} {floor(x):.12} {ceil(x):.12} {round(x):.12}")
        let a = abs(x) + 1e-3
        println(f"{exp(x / 1000.0):.12} {log(a):.12} {log10(a):.12} {pow(a, 0.37):.12} {atan2(x, 2.0):.12}")
    }
    println(f"{exp(1.0):.12} {exp(-700.0):.12} {exp(709.0):.12} {log(5e-320):.12} {asin(0.5):.12} {acos(-0.3):.12} {tan(1.2):.12} {fmod(7.5, 2.0):.12}")
    return 0
}
