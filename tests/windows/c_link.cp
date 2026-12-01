// static linking of MSVC-built C (see c_link.c): cpc links the lib.exe
// archive itself; what the code needs from the C runtime and kernel32 comes
// from ucrtbase.dll and kernel32.dll.

extern "c_link_msvc_archive.lib" {
    int32 big_frame(int32 n)
    const char * day_name(int32 d)
    int32 setup_value()
    int32 register_bye()
    int32 ids_ok()
    char * shout_copy(const char * s)
    int32 twice_plus_one(int32 x)
    float weighted(float a, float b, float c)
}
extern "c" void c_free(void * p) as "free"

int main()
{
    println(f"constructor set {setup_value()}")
    println(f"big frame: {big_frame(3)}")
    println(f"days: {day_name(0)} {day_name(4)} {day_name(7)} {day_name(9)}")
    let s = shout_copy("archive")
    println(f"back in .cp: {s}")
    c_free(s)
    println(f"twice_plus_one(20) = {twice_plus_one(20)}")
    println(f"weighted = {weighted(8.0, 16.0, 32.0):.3}")
    println(f"kernel32 ids ok: {ids_ok()}")
    println(f"atexit registered: {register_bye()}")
    println("main returns")
}
