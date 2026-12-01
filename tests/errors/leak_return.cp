// expect: memory leak: 'buf' is never freed: the return on line 7
int work(int n)
{
    let buf = alloc(64)
    buf[0] = (byte)n
    if (n < 0)
        return -1          // forgot the block on this path
    let r = (int)buf[0]
    free(buf)
    return r
}

int main() { println(work(3)); return 0 }
