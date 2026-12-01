// expect: storing a pointer into 'x' in 'g' leaves it dangling
int * g
void keep() { int x = 5; g = &x }
int main() { keep(); println(*g); return 0 }
