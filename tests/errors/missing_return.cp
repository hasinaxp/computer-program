// expect: can reach its end without returning a value
int f(int x) { if (x > 0) return 1 }
int main() { return f(1) }
