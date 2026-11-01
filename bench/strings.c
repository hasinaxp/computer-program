#include <stdio.h>
#include <stdlib.h>
#include <string.h>
int main(void)
{
    long total = 0;
    for (long i = 0; i < 2000000; i++)
    {
        char * s = malloc(48);
        snprintf(s, 48, "item %ld = %ld", i, i * 3);
        total += (long)strlen(s);
        free(s);
    }
    printf("%ld\n", total);
    return 0;
}
