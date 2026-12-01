// tight loop over a local array: indexing, loads/stores, compound assignment
int main()
{
    int sum = 0
    int a[1000]
    for (let r = 0; r < 200000; r++)
        for (let i = 0; i < 1000; i++) { a[i] = a[i] + i; sum += a[i] & 7 }
    println(sum)
    return 0
}
