// expect: push() may move the items of 'v' while a 'for ... in v' walks them
import "ds"
int main()
{
    let v = ds.vector<int>{}
    v.push(1)
    for (let x in v) if (x < 10) v.push(x * 2)
    return 0
}
