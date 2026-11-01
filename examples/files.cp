// files and program arguments (std wraps the raw read/write/open syscalls).

int main()
{
    write_file("/tmp/cp_demo.txt", "written by a .cp program\n")
    let content = read_file("/tmp/cp_demo.txt")
    if (content != null) putstr(content)

    print(f"argc = {argc()}")
    if (argc() > 1) print(f"first arg: {arg(1)}")
    return 0
}
