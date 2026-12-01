// expect: expression result unused
int main()
{
    let a = 1
    let b = 2
    let total = a
        + b                     // a new statement: was silently dropped
    println(total)
    return 0
}
