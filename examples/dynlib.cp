// dynamic library loading (linux target): std maps the shared object, applies
// its relocations and resolves symbols. call into C code with __ccall.
//
// build the plugin first:
//     cc -shared -fPIC -nostdlib -o examples/plugin.so examples/plugin.c

int main()
{
    let lib = load_dynamic_lib("examples/plugin.so")
    if (lib.base == null)
    {
        print("could not load examples/plugin.so")
        print("build it:  cc -shared -fPIC -nostdlib -o examples/plugin.so examples/plugin.c")
        return 1
    }

    let add = load_dynamic_func(lib, "add")
    let mul = load_dynamic_func(lib, "mul")
    print(f"add(20, 22) = {__ccall(add, 20, 22)}")
    print(f"mul(6, 7)   = {__ccall(mul, 6, 7)}")
    return 0
}
