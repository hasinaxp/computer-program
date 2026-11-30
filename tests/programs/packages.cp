// packages: _package.cp, submodules, re-exports, relative imports
import "geo"
import "geo.shapes" as sh
from "geo" import describe, lines
from "geo/solid" import volume

int main()
{
    print(geo.describe(), describe(), geo.VERSION)
    print(geo.area(geo.circle(1.0)), sh.area(sh.square(3.0)), geo.shapes.scaled(2.0))
    print(geo.lines.length(3.0, 4.0), lines.length(6.0, 8.0))    // loaded on first use
    print(geo.solid.volume(2.0), volume(3.0), geo.solid.cube.edges(), geo.solid.cube.owner())
    geo.shapes.shape_t s = geo.square(2.0)
    print(match (s) { geo.circle(r) => r, square(x) => x * 10.0 })
    print(f"{geo.area(s)} {geo.solid.cube.edges()}")
    return 0
}
