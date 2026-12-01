#include <stdio.h>
static long queens(long all, long cols, long d1, long d2)
{
    if (cols == all) return 1;
    long count = 0, free_ = all & ~(cols | d1 | d2);
    while (free_ != 0)
    {
        long bit = free_ & -free_;
        free_ -= bit;
        count += queens(all, cols | bit, ((d1 | bit) << 1) & all, (d2 | bit) >> 1);
    }
    return count;
}
static long rows[9], cols[9], boxes[9];
static int solve(long * grid, long pos)
{
    while (pos < 81 && grid[pos] != 0) pos++;
    if (pos == 81) return 1;
    long r = pos / 9, c = pos % 9, b = r / 3 * 3 + c / 3;
    long used = rows[r] | cols[c] | boxes[b];
    for (long d = 1; d <= 9; d++)
    {
        long bit = 1L << d;
        if ((used & bit) != 0) continue;
        grid[pos] = d;
        rows[r] |= bit; cols[c] |= bit; boxes[b] |= bit;
        if (solve(grid, pos + 1)) return 1;
        rows[r] &= ~bit; cols[c] &= ~bit; boxes[b] &= ~bit;
    }
    grid[pos] = 0;
    return 0;
}
int main(void)
{
    long n = 13;
    long q = queens((1L << n) - 1, 0, 0, 0);
    const char * puzzle = "..............3.85..1.2.......5.7.....4...1...9.......5......73..2.1........4...9";
    long grid[81], check = 0;
    for (long rep = 0; rep < 1; rep++)
    {
        for (long i = 0; i < 9; i++) { rows[i] = 0; cols[i] = 0; boxes[i] = 0; }
        for (long i = 0; i < 81; i++)
        {
            grid[i] = puzzle[i] == '.' ? 0 : puzzle[i] - '0';
            if (grid[i] != 0)
            {
                long bit = 1L << grid[i];
                rows[i / 9] |= bit; cols[i % 9] |= bit; boxes[i / 27 * 3 + i % 9 / 3] |= bit;
            }
        }
        if (solve(grid, 0)) for (long i = 0; i < 81; i++) check = check * 7 + grid[i] & 0xffffffff;
    }
    printf("%ld %ld\n", q, check);
    return 0;
}
