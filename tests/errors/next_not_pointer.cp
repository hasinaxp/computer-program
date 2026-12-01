// expect: __next__ must return a pointer
struct it_t { int a }
int __next__(it_t & i) => 0
int main() { it_t z = {1}; for (let x in z) println(x); return 0 }
