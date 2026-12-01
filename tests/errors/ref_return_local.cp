// expect: leaves it dangling
int & bad(int x) => x
int main() { println(bad(1)) }
