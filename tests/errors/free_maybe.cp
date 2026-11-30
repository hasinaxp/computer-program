// expect: double free: 'p' may already be freed
int main(int argc, char ** argv) {
    let p = alloc(8)
    if (argc > 0) free(p)
    free(p)
    return 0
}
