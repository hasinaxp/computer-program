// expect: returning 's' leaves a dangling pointer
struct h_t { char * s }
h_t f() { let s = f"hi{2}"; return h_t{s} }
int main() { println(f().s); return 0 }
