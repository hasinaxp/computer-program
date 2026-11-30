// dynamic library loading: on linux std maps the shared object, applies its
// relocations and resolves symbols itself; on windows it asks LoadLibrary.
// call into C code with __ccall.
//
// build the plugin first (see examples/plugin.c):
//     linux:    cc -shared -fPIC -nostdlib -o examples/plugin.so examples/plugin.c
//     windows:  clang -shared -nostdlib -Wl,-noentry -o examples/plugin.dll examples/plugin.c

int main()
{
    let path = __windows() ? "examples/plugin.dll" : "examples/plugin.so"
    let lib = load_dynamic_lib(path)
    if (lib.base == null)
    {
        print(f"could not load {path}: build it as examples/plugin.c says")
        return 1
    }

    let add = load_dynamic_func(lib, "add")
    let mul = load_dynamic_func(lib, "mul")
    print(f"add(20, 22) = {__ccall(add, 20, 22)}")
    print(f"mul(6, 7)   = {__ccall(mul, 6, 7)}")
    return 0
}
