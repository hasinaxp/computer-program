struct p_t { int x; int y }
p_t mk() { p_t r = {1, 2}; defer r.x = 50; return r }
int, int two() { int a = 1; defer a = 7; return a, a }
int noret(int v) { if (v) return 5; return 0 }
int main()
{
    let c = 'a'
    print(c)
    let p = mk()
    print(p.x)
    let x, y = two()
    print(x)
    print(noret(0))
    int q = 9223372036854775807
    print(q + 1)
    return 0
}
