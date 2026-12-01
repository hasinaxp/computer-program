// expect: can't iterate 'z_t'
struct z_t { int a }
int main() { z_t z = {1}; for (let x in z) println(x); return 0 }
