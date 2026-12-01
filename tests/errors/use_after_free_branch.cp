// expect: use of 'p', which may be freed
int main(int argc, char ** argv) {
    let p = (char *)alloc(8)
    if (argc > 0) { free(p) }
    println((int)p[0])
    return 0
}
