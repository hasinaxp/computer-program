// expect: did you mean geometry.dist?
import "../programs/mods/geometry"
int main() { let p = geometry.point(1.0, 2.0); return (int)dist(p, p) }
