#include <stdio.h>
#include <stdint.h>
#include <math.h>
typedef struct { double x, y, z; } v3;
typedef struct { v3 c; double r; v3 color; double refl; } sphere;
static v3 add(v3 a, v3 b) { v3 r = {a.x + b.x, a.y + b.y, a.z + b.z}; return r; }
static v3 sub(v3 a, v3 b) { v3 r = {a.x - b.x, a.y - b.y, a.z - b.z}; return r; }
static v3 scale(v3 a, double s) { v3 r = {a.x * s, a.y * s, a.z * s}; return r; }
static v3 mul(v3 a, v3 b) { v3 r = {a.x * b.x, a.y * b.y, a.z * b.z}; return r; }
static double dot(v3 a, v3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
static v3 unit(v3 a) { return scale(a, 1.0 / sqrt(dot(a, a))); }
static v3 vec(double x, double y, double z) { v3 r = {x, y, z}; return r; }
static sphere scene[6];
static v3 light;
static double hit(sphere * s, v3 o, v3 d)
{
    v3 oc = sub(o, s->c);
    double b = dot(oc, d);
    double disc = b * b - (dot(oc, oc) - s->r * s->r);
    if (disc < 0.0) return -1.0;
    double sq = sqrt(disc);
    if (-b - sq > 0.0001) return -b - sq;
    if (-b + sq > 0.0001) return -b + sq;
    return -1.0;
}
static long nearest(v3 o, v3 d, double * best)
{
    long found = -1;
    *best = 1.0e30;
    for (long i = 0; i < 6; i++)
    {
        double t = hit(&scene[i], o, d);
        if (t > 0.0 && t < *best) { *best = t; found = i; }
    }
    return found;
}
static v3 trace(v3 o, v3 d, long depth)
{
    double t = 0.0;
    long i = nearest(o, d, &t);
    if (i < 0) return vec(0.2, 0.3, 0.5 + 0.5 * d.y);
    v3 p = add(o, scale(d, t));
    v3 n = unit(sub(p, scene[i].c));
    v3 l = unit(sub(light, p));
    double shade = 0.1, ts = 0.0;
    double diffuse = dot(n, l);
    if (diffuse > 0.0 && nearest(p, l, &ts) < 0) shade += diffuse * 0.9;
    v3 local = scale(scene[i].color, shade);
    double refl = scene[i].refl;
    if (depth >= 4 || refl == 0.0) return local;
    v3 r = sub(d, scale(n, 2.0 * dot(d, n)));
    return add(scale(local, 1.0 - refl), scale(mul(trace(p, r, depth + 1), scene[i].color), refl));
}
static void put(int i, double cx, double cy, double cz, double r, double red, double green, double blue, double refl)
{
    sphere s = {vec(cx, cy, cz), r, vec(red, green, blue), refl};
    scene[i] = s;
}
static long channel(double v) { return v <= 0.0 ? 0 : v >= 1.0 ? 255 : (long)(v * 255.0); }
int main(void)
{
    put(0, 0.0, -1000.0, 0.0, 999.0, 0.8, 0.8, 0.8, 0.3);
    put(1, 0.0, 0.0, 6.0, 1.0, 0.9, 0.2, 0.2, 0.5);
    put(2, -2.2, 0.2, 7.0, 1.2, 0.2, 0.9, 0.2, 0.4);
    put(3, 2.2, -0.2, 5.5, 0.8, 0.2, 0.3, 0.9, 0.6);
    put(4, 0.8, 1.6, 8.0, 0.9, 0.9, 0.9, 0.3, 0.7);
    put(5, -0.9, -0.6, 4.2, 0.4, 0.9, 0.6, 0.1, 0.2);
    long w = 800, h = 600, sum = 0;
    uint64_t hash = 17;
    v3 eye = vec(0.0, 0.5, -1.0);
    for (long frame = 0; frame < 8; frame++)
    {
        light = vec(-5.0 + (double)frame * 1.5, 8.0, -3.0);
        for (long y = 0; y < h; y++)
            for (long x = 0; x < w; x++)
            {
                v3 d = unit(vec((double)(x - w / 2) / (double)h, (double)(h / 2 - y) / (double)h, 1.0));
                v3 c = trace(eye, d, 0);
                long r = channel(c.x), g = channel(c.y), b = channel(c.z);
                sum += r + g + b;
                hash = hash * 31 + (uint64_t)(r * 65536 + g * 256 + b);
            }
    }
    printf("%ld %lu\n", sum, (unsigned long)(hash % 1000000007ull));
    return 0;
}
