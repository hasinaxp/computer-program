#include <stdio.h>
int main(void)
{
    long sum = 0;
    long a[1000] = {0};
    for (long r = 0; r < 200000; r++)
        for (long i = 0; i < 1000; i++) { a[i] = a[i] + i; sum += a[i] & 7; }
    printf("%ld\n", sum);
    return 0;
}
