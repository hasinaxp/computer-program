// defer runs at scope exit, in reverse order - even on early return or break.

int process(bool early)
{
    println("open resource")
    defer println("close resource")   // guaranteed, whatever path we leave by
    defer println("flush buffers")    // registered later -> runs first

    if (early)
    {
        println("  early return!")
        return 1
    }
    println("  normal path")
    return 0
}

int main()
{
    process(false)
    println("---")
    process(true)
    println("---")

    for (let i in 0..3)
    {
        defer println(f"  end of iteration {i}")   // per iteration scope
        println(f"iteration {i}")
        if (i == 2) { println("  breaking"); break }   // defers still run
    }

    println("---")
    let fd = open("/tmp/cp_defer.txt", 577, 420)   // creat | wronly | trunc
    defer close(fd)
    defer println("file closed")
    write(fd, "hi\n", 3)
    println(f"wrote {3} bytes")
    return 0
}
