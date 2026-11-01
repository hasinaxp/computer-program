// allocation heavy: building short strings, freed as they go (memory efficiency)
int main()
{
    let total = 0
    for (let i = 0; i < 2000000; i++)
    {
        let s = f"item {i} = {i * 3}"
        total += len(s)
        free(s)
    }
    print(total)
    return 0
}
