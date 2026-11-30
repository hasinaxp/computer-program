// expect: a range gives values, not references
int main() { for (let& i in 0..3) print(i); return 0 }
