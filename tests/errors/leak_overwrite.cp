// expect: memory leak: assigning to 'p' loses the block it got from alloc on line 4
void fill()
{
    let p = alloc(16)
    p[0] = 1
    p = alloc(32)
    free(p)
}

int main() { fill(); return 0 }
