// backtracking search: count every n-queens solution for n = 13 with bitmasks, plus a sudoku solver
int queens(int all, int cols, int d1, int d2)
{
    if (cols == all) return 1
    let count = 0
    let free_ = all & ~(cols | d1 | d2)
    while (free_ != 0)
    {
        let bit = free_ & -free_
        free_ -= bit
        count += queens(all, cols | bit, ((d1 | bit) << 1) & all, (d2 | bit) >> 1)
    }
    return count
}

int rows[9]
int cols[9]
int boxes[9]

bool solve(int * grid, int pos)
{
    while (pos < 81 && grid[pos] != 0) pos++
    if (pos == 81) return true
    let r = pos / 9
    let c = pos % 9
    let b = r / 3 * 3 + c / 3
    let used = rows[r] | cols[c] | boxes[b]
    for (let d = 1; d <= 9; d++)
    {
        let bit = 1 << d
        if ((used & bit) != 0) continue
        grid[pos] = d
        rows[r] |= bit
        cols[c] |= bit
        boxes[b] |= bit
        if (solve(grid, pos + 1)) return true
        rows[r] &= ~bit
        cols[c] &= ~bit
        boxes[b] &= ~bit
    }
    grid[pos] = 0
    return false
}

int main()
{
    let n = 13
    let q = queens((1 << n) - 1, 0, 0, 0)
    // a puzzle made for brute force solvers (many backtracks), solved repeatedly
    let puzzle = "..............3.85..1.2.......5.7.....4...1...9.......5......73..2.1........4...9"
    int grid[81]
    let check = 0
    for (let rep = 0; rep < 1; rep++)
    {
        for (let i = 0; i < 9; i++) { rows[i] = 0; cols[i] = 0; boxes[i] = 0 }
        for (let i = 0; i < 81; i++)
        {
            grid[i] = puzzle[i] == '.' ? 0 : (int)puzzle[i] - '0'
            if (grid[i] != 0)
            {
                let bit = 1 << grid[i]
                rows[i / 9] |= bit
                cols[i % 9] |= bit
                boxes[i / 27 * 3 + i % 9 / 3] |= bit
            }
        }
        if (solve(grid, 0)) for (let i = 0; i < 81; i++) check = check * 7 + grid[i] & 0xffffffff
    }
    println(f"{q} {check}")
    return 0
}
