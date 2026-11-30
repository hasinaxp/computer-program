// defer runs at scope exit, in reverse order - even on early return or break.

int process(bool early)
{
    print("open resource")
    defer print("close resource")   // guaranteed, whatever path we leave by
    defer print("flush buffers")    // registered later -> runs first

    if (early)
    {
        print("  early return!")
        return 1
    }
    print("  normal path")
    return 0
}

int main()
{
    process(false)
    print("---")
    process(true)
    print("---")

    for (let i in 0..3)
    {
        defer print(f"  end of iteration {i}")   // per iteration scope
        print(f"iteration {i}")
        if (i == 2) { print("  breaking"); break }   // defers still run
    }

    print("---")
    let fd = open("/tmp/cp_defer.txt", 577, 420)   // creat | wronly | trunc
    defer close(fd)
    defer print("file closed")
    write(fd, "hi\n", 3)
    print(f"wrote {3} bytes")
    return 0
}
