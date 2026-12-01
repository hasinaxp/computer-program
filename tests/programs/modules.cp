// modules: import, as, from, qualified names, privacy, cycles
import "mods/geometry"
import "mods/parity" as par
from "mods/geometry" import point_t, dist

float area(float w, float h) => w * h            // main's own 'area': no clash

int main()
{
    let a = geometry.point(3.0, 4.0)
    point_t b = {6.0, 8.0}                        // from-imported type
    geometry.point_t c = a + b                    // module operator
    println(c)                                      // module __str__
    println(f"{a.norm()} {dist(a, b)} {geometry.dist(a, c)}")
    let unit = geometry.UNIT                      // a module's define
    println(f"made {geometry.made} unit {unit} axis {geometry.vertical}")
    println(f"{geometry.area(geometry.circle(1.0)):.4} {geometry.area(geometry.square(3.0))} {area(2.0, 5.0)}")
    let s = geometry.empty
    println(match (s) { geometry.empty => "empty", else => "not empty" })
    let bx = geometry.boxed(7)
    geometry.box_t<char *> named = {"pi", 3}
    println(f"{bx.value} {bx.tag} {named.value} {named.tag}")
    println(f"{par.even(10)} {par.odd(7)} {geometry.is_even_len(3)} {par.far(b)}")
    return 0
}
