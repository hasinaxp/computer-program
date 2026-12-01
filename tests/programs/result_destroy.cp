// RESULT / OPTION holding a value with _on_destroy: destroyed exactly once,
// whichever way it leaves (kept, unwrapped, `?`, or_else, ignored, scope end)
import "ds"

int created
int destroyed
struct res_t { int id }
res_t make(int id) { created++; return res_t{id} }
void _on_destroy(res_t & r) { destroyed++ }
char * to_str(const res_t & r) => f"res {r.id}"

RESULT<res_t> get(int id) { if (id < 0) return ERR(NOT_FOUND); return OK(make(id)) }
OPTION<res_t> find(int id) { if (id < 0) return NONE; return SOME(make(id)) }
RESULT<res_t> pass(int id) { let r = get(id)?; return OK(r) }   // moved through
RESULT<int> id_of(int id) { let r = get(id)?; return OK(r.id) }   // r destroyed here
int take(res_t r) => r.id

void show(const char * what) { println(what, created - destroyed) }   // values alive

int main()
{
    { let r = get(1) }                                 // let unwraps: r is the res_t
    show("let")
    { RESULT<res_t> r = get(2); println(r ? "ok" : "err", r.error()) }   // kept whole, inspected
    show("kept")
    { RESULT<res_t> r = get(-1); println(r, r.error()) }
    show("err")
    get(3)                                             // ignored temporary
    show("ignored")
    println(take(get(4)))                              // passed by value
    show("passed")
    { RESULT<res_t> r = get(5); res_t v = r; println(v.id) }   // moved out of the local
    show("moved")
    println(take(pass(6).or_else(make(0))), take(get(-1).or_else(make(7))), id_of(8))
    show("or_else / ?")
    { let o = find(9); println(o.id) }
    { OPTION<res_t> o = find(-1); println(o ? "some" : "none") }
    show("option")
    { RESULT<res_t> r = get(10); r = get(11); println(r.error()) }   // assignment destroys the old value
    show("assign")
    {
        ds.vector<res_t> v = {}
        for (let i in 0..3) v.push(make(i))
    }
    println(created, destroyed)
    return 0
}
