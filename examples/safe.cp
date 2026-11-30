// compile with --safe: every array index and pointer dereference is checked.
//
//     ./cpc examples/safe.cp --safe -o safe && ./safe

int main()
{
    int a[4] = {1, 2, 3, 4}
    let sum = 0
    for (let x in a) sum += x
    print(f"sum = {sum}")

    let oops = 7
    print(a[oops])   // caught here: panic instead of silent corruption
    return 0
}
