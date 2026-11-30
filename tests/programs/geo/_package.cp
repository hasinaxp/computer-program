// the geo package: a folder with _package.cp. this file runs first and its
// names are geo.<name>; the other files are geo.<file>
from "shapes" import area, circle, square   // re-exported: geo.area, geo.circle
import "solid"                              // a package inside: geo.solid

define VERSION 2
float _scale = 2.0                          // private to the package, not the file

char * describe() => f"geo v{VERSION}"
