import "geometry"            // back edge of the cycle

bool even(int n) => n == 0 ? true : odd(n - 1)
bool odd(int n) => n == 0 ? false : even(n - 1)
float _sq(float v) => -1.0   // same private name as geometry's: no clash
float far(geometry.point_t p) => p.norm()
