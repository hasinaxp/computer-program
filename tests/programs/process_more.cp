// memmove / memcmp, and the process functions beyond spawn / wait /
// terminate: kill, the exit code without blocking, the parent's pid, exec.
// the program runs itself with "exec" to see exec replace a process.

import "process"

int main()
{
    if (argc() > 1 && str_eq(arg(1), "exec"))
    {
        let r = process.exec("sh", "-c", "echo exec replaced the child; exit 9")
        println(f"exec failed: {r}")                  // not reached
        return 1
    }

    // memmove both ways over the same buffer, memcmp's sign
    char b[32]
    memcpy(b, "abcdefghijklmnopqrstuvwxyz", 27)
    memmove(b + 2, b, 20)                            // dst after src: copied from the end
    println((char *)b)                                 // ababcdefghijklmnopqrstwxyz
    memmove(b, b + 2, 20)                            // dst before src: forward
    println((char *)b)                                 // abcdefghijklmnopqrststwxyz (20 moved back)
    println(memcmp("abc", "abd", 3) < 0, memcmp("abd", "abc", 3) > 0, memcmp("ab\xff", "ab\x01", 3) > 0, memcmp("same", "same", 4))

    // parent pid: ours is someone else's
    println(process.parent_id() > 0, process.parent_id() != process.id())

    // the exit code without blocking: "try again" while it runs
    let slow = process.spawn("sleep", "1").or_else(-1)
    println(process.exit_code(slow))                   // error: try again
    println(process.wait(slow))                        // 0
    println(!process.exit_code(slow))                  // true: reaped already

    let quick = process.spawn("sh", "-c", "exit 5").or_else(-1)
    while (true)
    {
        RESULT<int> code = process.exit_code(quick)  // the whole result: "let" would unwrap it
        if (code) { println(code); break }             // 5
        sleep_ms(10)
    }

    // kill: 128 + SIGKILL
    let doomed = process.spawn("sleep", "5").or_else(-1)
    println(process.kill(doomed), process.wait(doomed)) // 0 137
    println(!process.kill(doomed))                     // true: no such child any more

    // exec: the child becomes sh, which exits 9
    let me = process.spawn(arg(0), "exec").or_else(-1)
    println(process.wait(me))                          // 9
    println(process.exec("/no/such/program"))          // error: not found (and we're still here)
}
