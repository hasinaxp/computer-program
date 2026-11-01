#include <stdio.h>
#include <stdlib.h>
int main(void)
{
    long n = 20000000;
    unsigned char * s = malloc(n + 1);
    long count = 0;
    for (long rep = 0; rep < 5; rep++)
    {
        for (long i = 0; i <= n; i++) s[i] = 1;
        s[0] = 0;
        s[1] = 0;
        for (long i = 2; i * i <= n; i++)
            if (s[i])
                for (long j = i * i; j <= n; j += i) s[j] = 0;
        count = 0;
        for (long i = 0; i <= n; i++) if (s[i]) count++;
    }
    printf("%ld\n", count);
    return 0;
}
