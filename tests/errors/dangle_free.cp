// expect: 'd' is dangling: it points into 's', freed on line 6
import "ds"
int main()
{
    let s = (int *)alloc(16)
    let d = ds.view(s, 4); free(s)
    println(d[0])
    return 0
}
