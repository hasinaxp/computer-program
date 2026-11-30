/* the C side of tests/programs/c_static.cp, linked into the executable by
 * cpc itself. tests/run_tests.sh builds it as an archive of two members:
 *     cc -c -O2 -DPART1 -o a.o c_static.c; cc -c -O2 -DPART2 -o b.o c_static.c
 *     ar rcs c_static.a a.o b.o
 * part 1 is what the program calls; part 2 only what part 1 needs (pulled in
 * from the archive for it).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#ifdef PART1
int counter = 5;                 /* data */
int zeroed;                      /* bss / common */
static const char * names[] = { "zero", "one", "two" };
static int add(int a, int b) { return a + b; }
static int mul(int a, int b) { return a * b; }
static int (*ops[])(int, int) = { add, mul };  /* addresses relocated in data */
int helper_twice(int x);         /* in part 2 */
__attribute__((constructor)) static void setup(void) { counter = 100; }

long apply_op(int which, long a, long b) { return ops[which](a, b); }
const char * name_of(int i) { return names[i % 3]; }
int get_counter(void) { return counter + zeroed; }
void shout(const char * s) { fprintf(stdout, "C says: %s (%zu chars)\n", s, strlen(s)); } /* stdout: a copy relocation */
char * dup_upper(const char * s)
{
    char * r = malloc(strlen(s) + 1);
    int i = 0;
    for (; s[i]; i++) r[i] = s[i] >= 'a' && s[i] <= 'z' ? s[i] - 32 : s[i];
    r[i] = 0;
    return r;
}
int twice_plus(int x) { zeroed++; return helper_twice(x) + 1; }
#endif

#ifdef PART2
int helper_twice(int x) { return 2 * x; }
double hyp(double a, double b) { return sqrt(a * a + b * b); } /* libm */
#endif
