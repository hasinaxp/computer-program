// constant folding must compute exactly what the machine would at runtime
import "math"

int sq(int x) => x * x
int pick(bool fast, int a, int b) { if (fast) return a; return b }

int main() {
    int big = 9223372036854775807
    print(big + 1)                       // wraps
    print(1 << 65, -16 >> 2, 7 / -2, 7 % -2, -7 % 2)
    uint u = (uint)-1
    print(u > 1, u / 2, -1 < 1)
    print((int)1e30, (int)-2.9, (int)2.9)
    float zero = 0.0
    float nan = zero / zero
    print(nan == nan, nan != nan, nan < 1.0)
    print(math.sqrt(16.0), 1.0 / 3.0, -(2.5))
    print(sq(7) + sq(3), pick(true, 1, 2), pick(false, 1, 2))
    byte b = (byte)(250 + 10)
    char c = (char)300
    print(b, c, !0, !5, ~0)
    int x = 10 + 20 * 3
    int y = x / 7
    if (y == 10) { print("folded branch") } else { print("wrong") }
    return 0
}
