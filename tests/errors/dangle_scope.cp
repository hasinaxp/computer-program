// expect: 'p' is dangling: it points into 'x', whose block
int main()
{
    int * p = null
    {
        int x = 3
        p = &x
    }
    println(*p)
    return 0
}
