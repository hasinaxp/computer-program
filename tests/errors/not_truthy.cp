// expect: is not a truth value
struct z_t { int a }
int main() { z_t z = {1}; if (z) return 1; return 0 }
