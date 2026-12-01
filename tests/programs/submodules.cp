// submodule blocks: nesting, siblings, the parent's names / macros / privates, from-import
import "mods/nested" as geo
from "mods/nested" import inner
int main()
{
    geo.inner.pt_t p = {1, 2}
    println(geo.inner.scaled(1), geo.use_inner(), geo.inner.via_sibling(), geo.inner.deep.f(), inner.scaled(0), p.x)
    return 0
}
