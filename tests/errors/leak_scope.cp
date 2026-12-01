// expect: memory leak: 't' is never freed: it is still allocated when its block ends
int total(int * a, int n) { let s = 0; for (let i = 0; i < n; i++) s += a[i]; return s }

int main()
{
    let sum = 0
    for (let i = 0; i < 10; i++)
    {
        let t = (int *)alloc(80)     // a new block every turn, none freed
        t[0] = i
        sum += total(t, 10)          // total only reads it
    }
    println(sum)
    return 0
}
