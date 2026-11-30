/* the C side of tests/windows/c_link.cp: MSVC-built code linked into the
 * executable by cpc. tests/run_tests_windows.sh builds it with cl into two
 * objects and a lib.exe archive:
 *     cl /c /O2 /DPART1 /Fo:a.obj c_link.c   cl /c /O2 /DPART2 /Fo:b.obj c_link.c
 *     lib /out:c_link_msvc_archive.lib a.obj b.obj
 * what it touches: /GS stack cookies, __chkstk (a big frame), a switch jump
 * table (__ImageBase + rva relocations), the inline stdio functions in both
 * objects (duplicate COMDATs), strdup (an oldnames alias), atexit, a
 * .CRT$XCU constructor, and kernel32 called with and without dllimport.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#ifdef PART1
__declspec(dllimport) unsigned long __stdcall GetCurrentProcessId(void);  /* through __imp_ */
unsigned long __stdcall GetCurrentThreadId(void);                        /* through a stub */

int ready;
static void setup(void) { ready = 7; }
#pragma section(".CRT$XCU", read)
__declspec(allocate(".CRT$XCU")) void (*setup_entry)(void) = setup; /* global: clang drops an unused static one */

static void bye(void) { printf("C atexit ran\n"); }

int part2_twice(int x);

int big_frame(int n)              /* 20000 bytes of locals: __chkstk, and a cookie */
{
    char buf[20000];
    for (int i = 0; i < (int)sizeof buf; i++) buf[i] = (char)(i * n);
    int sum = 0;
    for (int i = 0; i < (int)sizeof buf; i += 1000) sum += (unsigned char)buf[i];
    return sum;
}

const char * day_name(int d)      /* dense cases: a jump table */
{
    switch (d)
    {
        case 0: return "mon"; case 1: return "tue"; case 2: return "wed"; case 3: return "thu";
        case 4: return "fri"; case 5: return "sat"; case 6: return "sun"; case 7: return "never";
        default: return "?";
    }
}

int setup_value(void) { return ready; }
int register_bye(void) { return atexit(bye); }
int ids_ok(void) { return GetCurrentProcessId() != 0 && GetCurrentThreadId() != 0; }

char * shout_copy(const char * s)
{
    char * r = strdup(s);
    for (char * p = r; *p; p++) if (*p >= 'a' && *p <= 'z') *p -= 32;
    fprintf(stdout, "C copied '%s'\n", r);
    return r;
}

int twice_plus_one(int x) { return part2_twice(x) + 1; }
#endif

#ifdef PART2
static const double weights[3] = { 0.5, 0.25, 0.125 };
double scratch[16];               /* bss */

int part2_twice(int x) { fprintf(stdout, "part 2 doubles %d\n", x); return 2 * x; }
double weighted(double a, double b, double c)
{
    scratch[0] = a * weights[0] + b * weights[1] + c * weights[2];
    return sqrt(scratch[0]) + cos(0.0);
}
#endif
