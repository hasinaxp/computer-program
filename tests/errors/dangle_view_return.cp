// expect: returning a view into 'v' leaves it dangling
import "ds"
ds.data_view<int> firsts()
{
    let v = ds.vector<int>{}
    v.push(1)
    return v.slice(0, 1)          // v is freed when firsts returns
}
int main() { println(firsts()); return 0 }
