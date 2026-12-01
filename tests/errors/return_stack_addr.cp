// expect: returning the address of 'x' leaves a dangling pointer
int * f() { int x = 5; return &x }
int main() { println(*f()); return 0 }
