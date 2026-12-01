// allocation heavy: building short strings, freed automatically as they go (memory efficiency)
int main()
{
    let total = 0
    for (let i = 0; i < 2000000; i++)
    {
        let s = f"item {i} = {i * 3}"
        total += len(s)     // s is freed when the loop body ends
    }
    println(total)
    return 0
}
