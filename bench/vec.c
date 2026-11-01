#include <stdio.h>
typedef struct { double x, y, z; } v3;
static v3 add(v3 a, v3 b) { v3 r = {a.x + b.x, a.y + b.y, a.z + b.z}; return r; }
static v3 scale(v3 a, double s) { v3 r = {a.x * s, a.y * s, a.z * s}; return r; }
static double dot(v3 a, v3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
int main(void)
{
    v3 p = {0}, v = {1.0, 0.5, 0.25};
    double acc = 0.0;
    for (long i = 0; i < 20000000; i++)
    {
        p = add(p, scale(v, 0.001));
        acc += dot(p, v) * 0.000001;
    }
    printf("%ld %ld\n", (long)acc, (long)p.x);
    return 0;
}
