// loops, %, else-if chains. print is overloaded for ints and strings.
int main()
{
    for (let i = 1; i <= 20; i++)
    {
        if      (i % 15 == 0) print("fizzbuzz")
        else if (i % 3 == 0)  print("fizz")
        else if (i % 5 == 0)  print("buzz")
        else                  print(i)
    }
    return 0
}
