// load a shared library while the program runs and call into it through
// typed C function pointers (linux: the system's dlopen; windows: LoadLibrary).
//
// build the plugin first (any C compiler; see examples/plugin.c):
//     linux:    cc -shared -fPIC -o examples/plugin.so examples/plugin.c
//     windows:  clang -shared -o examples/plugin.dll examples/plugin.c

int main()
{
    let path = __windows() ? "examples/plugin.dll" : "./examples/plugin.so"
    let lib = load_dynamic_lib(path)
    if (!lib)
    {
        println(f"could not load {path}: {dynamic_error()}")
        return 1
    }

    let add = (extern fn(int, int) -> int)load_dynamic_func(lib, "add")
    let mul = (extern fn(int, int) -> int)load_dynamic_func(lib, "mul")
    println(f"add(20, 22) = {add(20, 22)}")
    println(f"mul(6, 7)   = {mul(6, 7)}")
    return 0
}
