#include <stdio.h>
int main(void)
{
    long w = 1000, h = 1000, count = 0;
    for (long y = 0; y < h; y++)
        for (long x = 0; x < w; x++)
        {
            double cr = 2.0 * x / w - 1.5;
            double ci = 2.0 * y / h - 1.0;
            double zr = 0.0, zi = 0.0;
            long it = 0;
            while (it < 200 && zr * zr + zi * zi < 4.0)
            {
                double t = zr * zr - zi * zi + cr;
                zi = 2.0 * zr * zi + ci;
                zr = t;
                it++;
            }
            count += it;
        }
    printf("%ld\n", count);
    return 0;
}
