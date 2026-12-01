define SCALE 10
int _secret() => 7
int top() => 1
submodule inner
{
    struct pt_t { int x; int y }
    int scaled(int v) => v * SCALE + top() + _secret()
    int via_sibling() => other.twice(3)
    submodule deep { int f() => inner.scaled(1) + 100 }
}
submodule other { int twice(int v) => v * 2 }
int use_inner() => inner.scaled(2)
