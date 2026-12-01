// static linking: C code compiled to an archive (see c_static.c) becomes part
// of the executable - cpc links it itself. what it needs from libc / libm the
// system loader provides.

extern "c_static.a" {
    int apply_op(int32 which, int a, int b)
    const char * name_of(int32 i)
    int32 get_counter()
    void shout(const char * s)
    char * dup_upper(const char * s)
    int32 twice_plus(int32 x)
    float hyp(float a, float b)
}
extern "c" void c_free(void * p) as "free"

int main()
{
    println(f"counter after the C constructor: {get_counter()}")
    println(f"apply_op: {apply_op(0, 40, 2)} {apply_op(1, 6, 7)}, name_of: {name_of(1)} {name_of(5)}")
    shout("hello")
    let u = dup_upper("static linking")
    println(u)
    c_free(u)
    println(f"twice_plus(20) = {twice_plus(20)}, counter now {get_counter()}, hyp(3, 4) = {hyp(3, 4)}")
    return 0
}
