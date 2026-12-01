// files and program arguments. lib/files.cp builds on std's raw read /
// write / open: files.read / files.write return a RESULT. used as a plain
// value, an error stops the program; or_else, `if (r)` or `?` handle it.
import "files"

int main()
{
    let path = f"{files.temp_dir()}/cp_demo.txt"
    files.write(path, "written by a .cp program\n")    // an error here would stop the program
    let content = files.read(path)                       // the string itself
    putstr(content)
    free(content)

    println(files.read("/no/such/file"))                   // printing shows it: error: not found
    let fallback = files.read("/no/such/file").or_else("(none)")
    println(fallback)
    RESULT<char *> r = files.read("/no/such/file")
    if (!r) println(f"could not read: {r.error()}")

    println(f"argc = {argc()}")
    if (argc() > 1) println(f"first arg: {arg(1)}")
    return 0
}
