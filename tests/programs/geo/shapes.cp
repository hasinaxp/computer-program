import "."                                  // this package: geo
enum shape_t { circle(float r), square(float side) }

float area(shape_t s) => match (s) { circle(r) => 3.0 * r * r, square(x) => x * x }
float scaled(float v) => v * geo._scale     // a package-private name
