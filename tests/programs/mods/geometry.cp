// a module: its names are geometry.<name> outside, _names stay inside
import "parity"              // a cycle: parity imports geometry back
import "math"

define UNIT 1.0

struct point_t { float x; float y }
template<T> struct box_t { T value; int tag }
enum axis_t { horizontal, vertical }
enum shape_t { circle(float r), square(float side), empty }

int made = 0                 // module state
let origin = point_t{0.0, 0.0}

point_t point(float x, float y) { made++; return point_t{x, y} }
float _sq(float v) => v * v                       // private
float dist(point_t a, point_t b) => math.sqrt(_sq(b.x - a.x) + _sq(b.y - a.y))
float norm(point_t p) => dist(origin, p)          // p.norm() from anywhere
point_t operator+(point_t a, point_t b) => point(a.x + b.x, a.y + b.y)
char * __str__(point_t p) => f"({p.x:.1}, {p.y:.1})"

float area(shape_t s)
{
    let area = match (s)                          // a local shadows the function
    {
        circle(r)    => math.PI * _sq(r)
        square(side) => _sq(side)
        empty        => 0.0
    }
    return area
}

template<T> box_t<T> boxed(T v) => box_t<T>{v, made}
bool is_even_len(int n) => parity.even(n)
