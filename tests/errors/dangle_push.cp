// expect: 'p' is dangling: it points into 'v', whose items may have moved in push()
import "ds"
int main()
{
    let v = ds.vector<int>{}
    v.push(1)
    let p = &v[0]                 // points into v's buffer
    v.push(2)                     // may reallocate it
    println(*p)
    return 0
}
