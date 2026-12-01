// files and program arguments (std wraps the raw read/write/open syscalls).
// read_file / write_file return a RESULT: used as a plain value, an error
// stops the program with its message; or_else, `if (r)` or `?` handle it.

int main()
{
    let path = f"{temp_dir()}/cp_demo.txt"
    write_file(path, "written by a .cp program\n")    // an error here would stop the program
    let content = read_file(path)                       // the string itself
    putstr(content)
    free(content)

    println(read_file("/no/such/file"))                   // printing shows it: error: not found
    let fallback = read_file("/no/such/file").or_else("(none)")
    println(fallback)
    RESULT<char *> r = read_file("/no/such/file")
    if (!r) println(f"could not read: {r.error()}")

    println(f"argc = {argc()}")
    if (argc() > 1) println(f"first arg: {arg(1)}")
    return 0
}
