// expect: return it as 'const int&'
struct P { int a }
int & r(const P & p) => p.a
int main() { P p = {.a = 1}; println(r(p)) }
