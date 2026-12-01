// structs by value, operator overloading, struct returns
struct v3 { float x; float y; float z }

v3 operator + (v3 a, v3 b)
{
    v3 r = {a.x + b.x, a.y + b.y, a.z + b.z}
    return r
}

v3 scale(v3 a, float s)
{
    v3 r = {a.x * s, a.y * s, a.z * s}
    return r
}

float dot(v3 a, v3 b) => a.x * b.x + a.y * b.y + a.z * b.z

int main()
{
    v3 p = {0}
    v3 v = {1.0, 0.5, 0.25}
    float acc = 0.0
    for (let i = 0; i < 20000000; i++)
    {
        p = p + scale(v, 0.001)
        acc += dot(p, v) * 0.000001
    }
    println(f"{(int)acc} {(int)p.x}")
    return 0
}
