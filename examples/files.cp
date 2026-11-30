// files and program arguments (std wraps the raw read/write/open syscalls).

int main()
{
    let path = f"{temp_dir()}/cp_demo.txt"
    write_file(path, "written by a .cp program\n")
    let content = read_file(path)
    if (content != null) putstr(content)

    print(f"argc = {argc()}")
    if (argc() > 1) print(f"first arg: {arg(1)}")
    return 0
}
