// the C runtime's stdio from .cp: libc on linux, the UCRT on windows (where
// printf and friends are not dll exports: cpc generates them over
// __stdio_common_*). the output goes to a file in the test, so print and
// printf only stay in order if they share C's stdout buffer.

extern "c" {
    int32 printf(const char * fmt, ...)
    int32 sprintf(char * buf, const char * fmt, ...)
    int32 snprintf(char * buf, uint n, const char * fmt, ...)
    int32 sscanf(const char * s, const char * fmt, ...)
    uint strlen(const char * s)
}

int main()
{
    print("print 1")
    printf("printf 2\n")
    print("print 3")

    // varargs past the registers: ints and floats in stack slots too
    printf("%d %.2f %d %.2f %d %.2f %s\n", (int32)1, 1.5, (int32)2, 2.25, (int32)3, 3.75, "end")

    char buf[64]
    let n = sprintf(buf, "%s=%05d|%-4s|%x", "id", (int32)42, "ab", (int32)255)
    print(f"sprintf: {(char *)buf} ({n})")

    let m = snprintf(buf, 6u, "%s", "truncated")   // C99: the length it wanted
    print(f"snprintf: {(char *)buf} wanted {m} got {strlen(buf)}")

    int32 a
    int32 b
    float x
    let k = sscanf("17 25 0.5", "%d %d %lf", &a, &b, &x)
    print(f"sscanf: {k} {a + b} {x:.2}")

    printf("last %g %e\n", 0.0001, 12345.678)
}
