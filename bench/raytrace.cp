// a small ray tracer: structs by value, operator overloading, recursion, sqrt
import "math"

struct v3 { float x; float y; float z }
struct sphere { v3 c; float r; v3 color; float refl }

v3 operator + (v3 a, v3 b) { v3 r = {a.x + b.x, a.y + b.y, a.z + b.z}; return r }
v3 operator - (v3 a, v3 b) { v3 r = {a.x - b.x, a.y - b.y, a.z - b.z}; return r }
v3 scale(v3 a, float s) { v3 r = {a.x * s, a.y * s, a.z * s}; return r }
v3 mul(v3 a, v3 b) { v3 r = {a.x * b.x, a.y * b.y, a.z * b.z}; return r }
float dot(v3 a, v3 b) => a.x * b.x + a.y * b.y + a.z * b.z
v3 unit(v3 a) => scale(a, 1.0 / math.sqrt(dot(a, a)))
v3 vec(float x, float y, float z) { v3 r = {x, y, z}; return r }

sphere scene[6]
v3 light

float hit(sphere & s, v3 o, v3 d)
{
    let oc = o - s.c
    let b = dot(oc, d)
    let disc = b * b - (dot(oc, oc) - s.r * s.r)
    if (disc < 0.0) return -1.0
    let sq = math.sqrt(disc)
    if (-b - sq > 0.0001) return -b - sq
    if (-b + sq > 0.0001) return -b + sq
    return -1.0
}

int nearest(v3 o, v3 d, float & best)
{
    let found = -1
    best = 1.0e30
    for (let i = 0; i < 6; i++)
    {
        let t = hit(scene[i], o, d)
        if (t > 0.0 && t < best) { best = t; found = i }
    }
    return found
}

v3 trace(v3 o, v3 d, int depth)
{
    float t = 0.0
    let i = nearest(o, d, t)
    if (i < 0) return vec(0.2, 0.3, 0.5 + 0.5 * d.y)
    let p = o + scale(d, t)
    let n = unit(p - scene[i].c)
    let l = unit(light - p)
    float shade = 0.1
    float ts = 0.0
    let diffuse = dot(n, l)
    if (diffuse > 0.0 && nearest(p, l, ts) < 0) shade += diffuse * 0.9
    let local = scale(scene[i].color, shade)
    let refl = scene[i].refl
    if (depth >= 4 || refl == 0.0) return local
    let r = d - scale(n, 2.0 * dot(d, n))
    return scale(local, 1.0 - refl) + scale(mul(trace(p, r, depth + 1), scene[i].color), refl)
}

void put(int i, float cx, float cy, float cz, float r, float red, float green, float blue, float refl)
{
    sphere s = {vec(cx, cy, cz), r, vec(red, green, blue), refl}
    scene[i] = s
}

int channel(float v) => v <= 0.0 ? 0 : v >= 1.0 ? 255 : (int)(v * 255.0)

int main()
{
    put(0, 0.0, -1000.0, 0.0, 999.0, 0.8, 0.8, 0.8, 0.3)
    put(1, 0.0, 0.0, 6.0, 1.0, 0.9, 0.2, 0.2, 0.5)
    put(2, -2.2, 0.2, 7.0, 1.2, 0.2, 0.9, 0.2, 0.4)
    put(3, 2.2, -0.2, 5.5, 0.8, 0.2, 0.3, 0.9, 0.6)
    put(4, 0.8, 1.6, 8.0, 0.9, 0.9, 0.9, 0.3, 0.7)
    put(5, -0.9, -0.6, 4.2, 0.4, 0.9, 0.6, 0.1, 0.2)
    let w = 800
    let h = 600
    let sum = 0
    uint hash = 17u
    let eye = vec(0.0, 0.5, -1.0)
    for (let frame = 0; frame < 8; frame++)
    {
        light = vec(-5.0 + (float)frame * 1.5, 8.0, -3.0)
        for (let y = 0; y < h; y++)
            for (let x = 0; x < w; x++)
            {
                let d = unit(vec((float)(x - w / 2) / (float)h, (float)(h / 2 - y) / (float)h, 1.0))
                let c = trace(eye, d, 0)
                let r = channel(c.x)
                let g = channel(c.y)
                let b = channel(c.z)
                sum += r + g + b
                hash = hash * 31u + (uint)(r * 65536 + g * 256 + b)
            }
    }
    println(f"{sum} {hash % 1000000007u}")
    return 0
}
