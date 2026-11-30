// nobody imports this: geo.lines.x loads it on first use
import "math"
from "." import _scale

float length(float x, float y) => math.sqrt(x * x + y * y) * _scale
