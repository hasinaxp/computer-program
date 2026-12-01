// functions as values, lambdas, arrays, references.

void sort(int * a, int n, fn(int, int) -> bool before)
{
    for (let i = 0; i < n; i++)
        for (let j = i + 1; j < n; j++)
            if (before(a[j], a[i])) swap(a[i], a[j])   // swap is a std template
}

void show(int * a, int n)
{
    for (let i = 0; i < n; i++) putstr(f"{a[i]} ")
    println("")
}

int main()
{
    int nums[8] = {5, 2, 8, 1, 9, 3, 7, 4}

    let asc = (int a, int b) => a < b          // a lambda in a variable
    sort(nums, 8, asc)                         // arrays decay to pointers
    show(nums, 8)

    sort(nums, 8, (int a, int b) => a > b)     // or written inline
    show(nums, 8)
    return 0
}
