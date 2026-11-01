void t(int x)
{
    print(f"-- x={x}")
    switch (x)
    {
        case 1: { defer print("d1") } break
        case 2: print("in case 2"); break
    }
    print("after switch")
}
void u(bool c)
{
    if (c) return
    defer print("never registered")
}
int main() { t(1); t(2); u(true); return 0 }
