// nums.tensor: creation, views, broadcasting, reductions, matmul, printing
import "nums"
import "math"

float naive_check(nums.tensor<float> & a, nums.tensor<float> & b, nums.tensor<float> & c)   // max |c - a @ b|
{
    float worst = 0
    for (let i in 0..a.shape[0]) for (let j in 0..b.shape[1])
    {
        float s = 0
        for (let p in 0..a.shape[1]) s += a.at(i, p) * b.at(p, j)
        worst = max(worst, abs(s - c.at(i, j)))
    }
    return worst
}

int main()
{
    let a = nums.arange(6.0).reshape(2, 3)
    println(a, a.shape_str(), len(a), a.numel())
    println(a.sum(), a.mean(), a.max(), a.min(), a.prod(), a.argmax(), a.var(), a.std(), a.norm())
    println(a.sum(0), a.sum(1), a.mean(0), a.max(1, true), a.argmax(0), a.var(1), a.min(0))

    // broadcasting with numbers and tensors, either side
    let col = nums.arange(3.0).reshape(3, 1)
    let row = nums.arange(4.0)
    println(col + row, 10.0 - row, row / 2, 2 * row)
    let t = a.clone()
    t += nums.array(100.0, 200.0, 300.0)
    t *= 2
    println(t)

    // views share memory: writes go through
    let v = nums.zeros(3, 4)
    v[1].fill(7.0)
    v.slice(1, 2, 4).fill(-1.0)
    v.at(0, 0) = 5.0
    v.transpose().at(3, 2) = 9.0
    println(v, v.transpose().is_contiguous(), v.slice(0, 0, 3, 2))
    let flat = v.flatten()
    println(flat.shape_str(), v.unsqueeze(0).shape_str(), v.unsqueeze(-1).squeeze().shape_str())
    println(nums.arange(24).reshape(2, -1, 4).permute(2, 0, 1).shape_str(), row.expand(2, 4))

    // integer and bool tensors, masks, conversions
    let x = nums.arange(-3, 4)
    println(x, x * x, x / 2, x.abs(), x.relu(), x > 0, nums.where(x > 0, x, 0), (x >= 0).count_nonzero())
    println(x.to_float() / 2.0, x.cast((int8)0), (x == 2).any(), (x < 10).all(), nums.equal(x, x.clone()))
    println(nums.arange(0.0, 1.0, 0.25), nums.linspace(0.0, 1.0, 5), nums.eye(2), nums.full((float32)1.5, 2))

    // unary math
    let u = nums.array(0.0, 1.0, 4.0)
    println(u.sqrt(), u.exp().log(), u.sigmoid(), u.tanh(), u.square(), -u, nums.pow(u, 0.5), u.clamp(0.5, 2.0))
    println(nums.maximum(u, nums.full(2.0, 3)), nums.allclose(u.sqrt().square(), u), u.map((float z) => z + 1.0))

    // matmul: 1-d, 2-d, batched, float32 / float / int, threaded sizes
    let m = nums.arange(6.0).reshape(2, 3)
    let w = nums.arange(12.0).reshape(3, 4)
    println(m @ w, m @ nums.array(1.0, 1.0, 1.0), nums.array(1.0, 2.0) @ m, nums.dot(row, row))
    println(nums.ones(2, 2, 3) @ w, nums.arange(6).reshape(2, 3) @ nums.arange(6).reshape(3, 2), nums.outer(row, row).sum())
    math.seed(7)
    let big_a = nums.randn(130, 67), big_b = nums.randn(67, 91)
    let big_c = big_a @ big_b
    println(naive_check(big_a, big_b, big_c) < 1e-9)
    let fa = big_a.to_float32(), fb = big_b.to_float32()
    let fc = (fa @ fb).to_float()
    println(nums.allclose(fc, big_c, 1e-3, 1e-3))
    nums.set_threads(4)
    let h = nums.rand(300, 200), k = nums.rand(200, 150)
    let hk = h @ k
    println(naive_check(h, k, hk) < 1e-9, hk.shape_str())
    let hk32 = (h.to_float32() @ k.to_float32()).to_float()
    println(nums.allclose(hk32, hk, 1e-4, 1e-3))

    // big float32 reductions run the SIMD paths
    let big = nums.arange(1000.0).to_float32()
    println(big.sum(), big.max(), big.min(), big.reshape(10, 100).sum(0).sum(), big.reshape(10, 100).max(1))

    // printing: summaries, 3-d, 0-d
    println(nums.arange(2000).reshape(40, 50))
    println(nums.arange(8).reshape(2, 2, 2), m.sum(0).sum(0, true).shape_str(), a.slice(1, 0, 1).sum(1))
    return 0
}
