struct V { int x; int y }
struct W { V vs[3] }
struct grid_t { int w; int h; int * data }
int g = 7
int & gr() => g
int & at(grid_t & m, int x, int y) => m.data[y * m.w + x]
const int & peek(const grid_t & m, int x, int y) => m.data[y * m.w + x]
V & pick(W & w, int i) => w.vs[i]
const V & cpick(const W & w, int i) => w.vs[i]
V & deref(V * p) => *p
void grow(int & x) { x *= 2 }
int main() {
    grid_t m = {.w = 3, .h = 3, .data = (int*)alloc(sizeof(int) * 9)}
    m.at(1, 2) = 5
    m.at(1, 2) += 1
    grow(m.at(1, 2))
    let v = m.at(1, 2)
    v = 0
    println(f"{m.peek(1, 2)} {v}")
    W w
    pick(w, 1).x = 5
    pick(w, 1).y += 2
    let c = pick(w, 1)
    c.x = 100
    gr() = 11
    deref(&w.vs[0]).y = 4
    println(f"{w.vs[1].x} {w.vs[1].y} {cpick(w, 1).x} {g} {w.vs[0].y}")
}
