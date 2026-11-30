// expect: double free: 'p' may already be freed
int main() {
    let p = alloc(8)
    for (let i in 0..2) free(p)
    return 0
}
