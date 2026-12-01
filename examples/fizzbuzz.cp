// loops, %, else-if chains. print is overloaded for ints and strings.
int main()
{
    for (let i = 1; i <= 20; i++)
    {
        if      (i % 15 == 0) println("fizzbuzz")
        else if (i % 3 == 0)  println("fizz")
        else if (i % 5 == 0)  println("buzz")
        else                  println(i)
    }
    return 0
}
