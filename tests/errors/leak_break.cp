// expect: memory leak: 'row' is never freed: the break on line 9
int main()
{
    let n = 0
    while (n < 100)
    {
        let row = (int *)alloc(8 * 16)
        row[0] = n
        if (row[0] == 50) break
        n += 1
        free(row)
    }
    println(n)
    return 0
}
