// ============================================================================
//  nums/tensor.cp - n-dimensional arrays (numpy / pytorch style)   import "nums"
//
//      let a = nums.arange(6.0).reshape(2, 3)       // [[0, 1, 2], [3, 4, 5]]
//      let b = nums.ones(3, 2)
//      let c = a @ b + 1.0                           // matmul, broadcasting
//      println(c, c.shape_str(), c.sum(), c.mean(0))
//      a.at(1, 2) = 9.0;  a[0].fill(-1.0)            // views write through
//      let x = nums.randn(64, 128).to_float32()      // float32: SIMD kernels
//
//  tensor<T>     data shape[] strides[] ndim size: a strided view of a shared,
//                reference counted buffer (views keep it alive)
//  create        zeros ones full(v, ...dims) empty_like zeros_like ones_like
//                arange(hi) arange(lo, hi[, step]) linspace eye array(...vals)
//                from_ptr(p, ...dims) rand randn (math.seed seeds them)
//  views         reshape(...dims, -1 infers) flatten transpose(t[, a, b]) permute
//                slice(dim, lo, hi[, step]) t[i] select(dim, i) squeeze unsqueeze
//                expand(...dims) share contiguous clone is_contiguous
//  elements      at(...idx) -> T&  item  fill  assign(dst, src)  map(f)
//  math          + - * / (tensor or number, either side, broadcasting) += -= *= /=
//                -t abs sqrt exp log sin cos tanh sigmoid relu square pow clamp
//                maximum minimum   to_float to_float32 to_int cast(t, tag)
//  compare       < <= > >= == != -> tensor<bool>  where(m, a, b) any all
//                count_nonzero equal allclose
//  reduce        sum prod mean max min var std norm argmax argmin: all of it,
//                or (dim[, keepdim]) for sum prod mean max min var std argmax argmin
//  linalg        matmul / a @ b (1-d, 2-d, batched with broadcasting) dot outer
//  misc          len(t) == shape[0], println(t) / f"{t}", shape_str, set_threads
//
//  cpu only. elementwise work walks the operands in memory order and merges
//  contiguous dimensions, so most ops are one flat loop; float32 / float run
//  as f32x4 / f64x2 SIMD. matmul is register tiled, cache blocked and split
//  over threads (nums.set_threads(n); 0 = every cpu). integer / is C's.
// ============================================================================

import "math"
import "thread"

const MAX_DIMS = 8
const _ST = 3 * MAX_DIMS   // a walk's strides: 3 operands

// an n-d view: element [i, j, ..] is data[i * strides[0] + j * strides[1] + ..]
template<T> struct tensor { T * data; int * _rc; int ndim; int size; int shape[MAX_DIMS]; int strides[MAX_DIMS] }

// the buffer is [refcount | pad | elements]: the last view frees it
template<T> void _on_destroy(tensor<T> & t)
{
    if (!t._rc) return
    *t._rc -= 1
    if (*t._rc == 0) free((char *)t._rc)
}

// ---- making tensors ---------------------------------------------------------------

template<T> tensor<T> _new(T tag, int nd, const int * shape)   // zeroed, contiguous
{
    if (nd > MAX_DIMS) __panic(f"nums: {nd} dimensions (at most {MAX_DIMS})")
    tensor<T> r = {}
    r.ndim = nd
    int n = 1
    for (let i = nd - 1; i >= 0; i--)
    {
        if (shape[i] < 0) __panic(f"nums: negative dimension {shape[i]}")
        r.shape[i] = shape[i]
        r.strides[i] = n
        n *= shape[i]
    }
    r.size = n
    r._rc = (int *)alloc(16 + n * sizeof(T))
    *r._rc = 1
    r.data = (T *)((char *)r._rc + 16)
    return r
}
template<T> tensor<T> _scalar(T * p) { tensor<T> r = {}; r.data = p; r.size = 1; return r }   // a 0-d view of *p, owns nothing
// another view of t's buffer (same shape): views share memory, like pytorch
template<T> tensor<T> share(const tensor<T> & t)
{
    tensor<T> r = {}
    memcpy((char *)&r, (char *)&t, sizeof(tensor<T>))
    if (r._rc) *r._rc += 1
    return r
}

tensor<float> zeros(...dims) => _new(0.0, dims.len, dims.values)   // float zeros of shape dims
tensor<float> ones(...dims) { let r = _new(0.0, dims.len, dims.values); fill(r, 1.0); return r }   // float ones
// every element v: the tensor's type is v's (full((float32)0, 3) is float32)
template<T> tensor<T> full(T v, ...dims) { let r = _new(v, dims.len, dims.values); fill(r, v); return r }
template<T> tensor<T> empty_like(const tensor<T> & t) => _new(*t.data, t.ndim, t.shape)   // zeroed, t's shape
template<T> tensor<T> zeros_like(const tensor<T> & t) => _new(*t.data, t.ndim, t.shape)
template<T> tensor<T> ones_like(const tensor<T> & t) { let r = _new(*t.data, t.ndim, t.shape); fill(r, 1); return r }
template<T> tensor<T> full_like(const tensor<T> & t, T v) { let r = _new(v, t.ndim, t.shape); fill(r, v); return r }

template<T> tensor<T> arange(T hi) => arange((T)0, hi, (T)1)     // 0, 1, .. < hi (int or float, from hi)
template<T> tensor<T> arange(T lo, T hi) => arange(lo, hi, (T)1)
template<T> tensor<T> arange(T lo, T hi, T step)                  // lo, lo + step, .. < hi
{
    if (step == 0) __panic("nums.arange: step is 0")
    int n = (int)math.ceil((float)(hi - lo) / (float)step)
    if (n < 0) n = 0
    let r = _new(lo, 1, &n)
    for (let i in 0..n) r.data[i] = lo + (T)i * step
    return r
}
tensor<float> linspace(float lo, float hi, int n)                 // n evenly spaced, both ends included
{
    let r = _new(0.0, 1, &n)
    for (let i in 0..n) r.data[i] = n == 1 ? lo : lo + (hi - lo) * i / (n - 1)
    return r
}
tensor<float> eye(int n)                                          // the n x n identity
{
    int s[2] = {n, n}
    let r = _new(0.0, 2, s)
    for (let i in 0..n) r.data[i * n + i] = 1.0
    return r
}
// a 1-d tensor of the values, typed by the first one: array(1.0, 2, 3)
template<T> tensor<T> array(T first, ...rest)
{
    int n = rest.len + 1
    let r = _new(first, 1, &n)
    r.data[0] = first
    int i = 1
    for (let v in rest) { r.data[i] = (T)v; i++ }
    return r
}
// a copy of the elements at p, shaped dims
template<T> tensor<T> from_ptr(const T * p, ...dims)
{
    let r = _new(*p, dims.len, dims.values)
    memcpy((char *)r.data, (char *)p, r.size * sizeof(T))
    return r
}
tensor<float> rand(...dims)                                       // uniform [0, 1)
{
    let r = _new(0.0, dims.len, dims.values)
    for (let i in 0..r.size) r.data[i] = math.random()
    return r
}
tensor<float> randn(...dims)                                      // standard normal (box-muller)
{
    let r = _new(0.0, dims.len, dims.values)
    for (let i = 0; i < r.size; i += 2)
    {
        let u = 1.0 - math.random(), v = math.random()
        let m = math.sqrt(-2.0 * math.log(u))
        r.data[i] = m * math.cos(math.TAU * v)
        if (i + 1 < r.size) r.data[i + 1] = m * math.sin(math.TAU * v)
    }
    return r
}

// ---- shape -----------------------------------------------------------------------

int _dim(int nd, int d) { let k = d < 0 ? d + nd : d; if (k < 0 || k >= nd) __panic(f"nums: dimension {d} out of range for {nd}-d"); return k }
template<T> int __len__(const tensor<T> & t) => t.ndim ? t.shape[0] : 1
template<T> int numel(const tensor<T> & t) => t.size                  // how many elements
template<T> char * shape_str(const tensor<T> & t)                     // "(2, 3)"
{
    _buf b = {}
    _put(b, "(")
    for (let i in 0..t.ndim) _put(b, i ? f", {t.shape[i]}" : f"{t.shape[i]}")
    _put(b, t.ndim == 1 ? ",)" : ")")
    return b.p
}
void _contig_strides(int nd, const int * shape, int * strides) { int n = 1; for (let i = nd - 1; i >= 0; i--) { strides[i] = n; n *= shape[i] } }
template<T> bool is_contiguous(const tensor<T> & t)
{
    int n = 1
    for (let i = t.ndim - 1; i >= 0; i--)
    {
        if (t.shape[i] != 1 && t.strides[i] != n) return false
        n *= t.shape[i]
    }
    return true
}
template<T> tensor<T> clone(const tensor<T> & t) { let r = empty_like(t); assign(r, t); return r }   // a fresh copy
template<T> tensor<T> contiguous(const tensor<T> & t) { if (is_contiguous(t)) return share(t); return clone(t) }   // t itself if it already is

// the same elements in a new shape (one dimension may be -1): a view when t is contiguous
template<T> tensor<T> reshape(const tensor<T> & t, ...dims)
{
    if (dims.len > MAX_DIMS) __panic("nums.reshape: too many dimensions")
    int shape[MAX_DIMS]
    int known = 1, infer = -1
    for (let i in 0..dims.len)
    {
        shape[i] = dims.values[i]
        if (shape[i] == -1) infer = i
        else known *= shape[i]
    }
    if (infer >= 0) shape[infer] = known ? t.size / known : 0
    if (infer >= 0 ? known * shape[infer] != t.size : known != t.size)
        __panic(f"nums.reshape: can't make {shape_str(t)} ({t.size} elements) into {dims.len} dims of {known}")
    let r = contiguous(t)
    r.ndim = dims.len
    for (let i in 0..dims.len) r.shape[i] = shape[i]
    _contig_strides(r.ndim, r.shape, r.strides)
    return r
}
template<T> tensor<T> flatten(const tensor<T> & t) => reshape(t, t.size)   // 1-d
// swap two dimensions (a view); transpose(t) swaps the last two (.T of a matrix)
template<T> tensor<T> transpose(const tensor<T> & t, int a, int b)
{
    let r = share(t)
    a = _dim(t.ndim, a); b = _dim(t.ndim, b)
    swap(r.shape[a], r.shape[b]); swap(r.strides[a], r.strides[b])
    return r
}
template<T> tensor<T> transpose(const tensor<T> & t) { if (t.ndim < 2) return share(t); return transpose(t, -2, -1) }
// reorder the dimensions: permute(t, 2, 0, 1) (a view)
template<T> tensor<T> permute(const tensor<T> & t, ...order)
{
    if (order.len != t.ndim) __panic(f"nums.permute: {order.len} dims given for a {t.ndim}-d tensor")
    let r = share(t)
    for (let i in 0..t.ndim)
    {
        let d = _dim(t.ndim, order.values[i])
        r.shape[i] = t.shape[d]; r.strides[i] = t.strides[d]
    }
    return r
}
// elements lo..hi-1 (every step-th) along dim: a view. negative lo / hi count from the end
template<T> tensor<T> slice(const tensor<T> & t, int dim, int lo, int hi, int step = 1)
{
    dim = _dim(t.ndim, dim)
    let n = t.shape[dim]
    if (lo < 0) lo += n
    if (hi < 0) hi += n
    lo = clamp(lo, 0, n); hi = clamp(hi, lo, n)
    if (step < 1) __panic("nums.slice: step must be >= 1")
    let r = share(t)
    r.data += lo * t.strides[dim]
    r.shape[dim] = (hi - lo + step - 1) / step
    r.strides[dim] *= step
    r.size = t.shape[dim] ? t.size / t.shape[dim] * r.shape[dim] : 0
    return r
}
// index i along dim, which goes away: a view
template<T> tensor<T> select(const tensor<T> & t, int dim, int i)
{
    dim = _dim(t.ndim, dim)
    let n = t.shape[dim]
    let k = i < 0 ? i + n : i
    if (k < 0 || k >= n) __panic(f"nums: index {i} out of range for dimension {dim} of size {n}")
    let r = share(t)
    r.data += k * t.strides[dim]
    for (let d = dim; d < t.ndim - 1; d++) { r.shape[d] = t.shape[d + 1]; r.strides[d] = t.strides[d + 1] }
    r.ndim--
    r.size = n ? t.size / n : 0
    return r
}
template<T> tensor<T> operator[](const tensor<T> & t, int i) => select(t, 0, i)   // t[i]: the i-th row, a view
template<T> tensor<T> unsqueeze(const tensor<T> & t, int dim)                   // a new size-1 dimension at dim
{
    if (t.ndim >= MAX_DIMS) __panic("nums.unsqueeze: too many dimensions")
    dim = _dim(t.ndim + 1, dim)
    let r = share(t)
    for (let d = t.ndim; d > dim; d--) { r.shape[d] = t.shape[d - 1]; r.strides[d] = t.strides[d - 1] }
    r.shape[dim] = 1
    r.strides[dim] = dim < t.ndim ? t.shape[dim] * t.strides[dim] : 1
    r.ndim++
    return r
}
template<T> tensor<T> squeeze(const tensor<T> & t, int dim)                     // drop size-1 dimension dim
{
    dim = _dim(t.ndim, dim)
    if (t.shape[dim] != 1) __panic(f"nums.squeeze: dimension {dim} has size {t.shape[dim]}, not 1")
    return select(t, dim, 0)
}
template<T> tensor<T> squeeze(const tensor<T> & t)                              // drop every size-1 dimension
{
    let r = share(t)
    r.ndim = 0
    for (let d in 0..t.ndim) if (t.shape[d] != 1) { r.shape[r.ndim] = t.shape[d]; r.strides[r.ndim] = t.strides[d]; r.ndim++ }
    return r
}
// broadcast to a bigger shape without copying (repeated elements have stride 0)
template<T> tensor<T> expand(const tensor<T> & t, ...dims)
{
    let r = share(t)
    r.ndim = dims.len
    r.size = 1
    for (let i in 0..dims.len) { r.shape[i] = dims.values[i]; r.size *= r.shape[i] }
    _bcast(t.ndim, t.shape, t.strides, r.ndim, r.shape, r.strides)
    return r
}

// ---- walking: every op is "for each line of the output, run a kernel" -------------
// the operands' strides are broadcast to one shape, size-1 dimensions dropped and
// adjacent dimensions merged where every operand is contiguous across them, so a
// contiguous op is a single line of t.size elements.

struct _walk { int nd; int inner; int n; int nops; int shape[MAX_DIMS]; int idx[MAX_DIMS]; int st[_ST]; int off[3]; int is[3] }

// t's strides seen through shape: missing / size-1 dimensions get stride 0
void _bcast(int tnd, const int * tsh, const int * tst, int nd, const int * shape, int * out)
{
    if (tnd > nd) __panic(f"nums: can't broadcast {tnd}-d to {nd}-d")
    for (let i in 0..nd)
    {
        let k = i - (nd - tnd)
        if (k < 0) { out[i] = 0; continue }
        if (tsh[k] == shape[i]) out[i] = tst[k]
        else if (tsh[k] == 1) out[i] = 0
        else __panic(f"nums: shapes don't broadcast: size {tsh[k]} against {shape[i]} in dimension {i}")
    }
}
// the broadcast shape of a and b, into shape; returns its ndim
int _bshape(int na, const int * sa, int nb, const int * sb, int * shape)
{
    let nd = na > nb ? na : nb
    for (let i in 0..nd)
    {
        let x = i - (nd - na) >= 0 ? sa[i - (nd - na)] : 1
        let y = i - (nd - nb) >= 0 ? sb[i - (nd - nb)] : 1
        if (x != y && x != 1 && y != 1) __panic(f"nums: shapes don't broadcast: {x} against {y}")
        shape[i] = x == 1 ? y : x
    }
    return nd
}
// st holds nops rows of MAX_DIMS strides for the dims in shape
void _walk_init(_walk & w, int nd, const int * shape, int nops, const int * st)
{
    w.nops = nops
    w.n = 1
    int m = 0
    for (let d in 0..nd)
    {
        w.n *= shape[d]
        if (shape[d] == 1) continue
        bool merge = m > 0
        for (let k = 0; merge && k < nops; k++) merge = w.st[k * MAX_DIMS + m - 1] == st[k * MAX_DIMS + d] * shape[d]
        if (merge) w.shape[m - 1] *= shape[d]
        else { w.shape[m] = shape[d]; m++ }
        for (let k in 0..nops) w.st[k * MAX_DIMS + m - 1] = st[k * MAX_DIMS + d]
    }
    w.inner = m ? w.shape[m - 1] : 1
    for (let k in 0..nops) w.is[k] = m ? w.st[k * MAX_DIMS + m - 1] : 0
    w.nd = m ? m - 1 : 0
}
bool _next(_walk & w)   // move to the next line; false after the last
{
    for (let d = w.nd - 1; d >= 0; d--)
    {
        w.idx[d]++
        for (let k in 0..w.nops) w.off[k] += w.st[k * MAX_DIMS + d]
        if (w.idx[d] < w.shape[d]) return true
        for (let k in 0..w.nops) w.off[k] -= w.st[k * MAX_DIMS + d] * w.shape[d]
        w.idx[d] = 0
    }
    return false
}
// o (shape) with a and b broadcast to it; b may be o itself for two operands
template<T, U, V> _walk _walk3(const tensor<T> & o, const tensor<U> & a, const tensor<V> & b, int nops)
{
    _walk w = {}
    int st[_ST]
    _bcast(o.ndim, o.shape, o.strides, o.ndim, o.shape, st)
    _bcast(a.ndim, a.shape, a.strides, o.ndim, o.shape, st + MAX_DIMS)
    _bcast(b.ndim, b.shape, b.strides, o.ndim, o.shape, st + 2 * MAX_DIMS)
    _walk_init(w, o.ndim, o.shape, nops, st)
    return w
}

// ---- elementwise kernels: one strided line each ------------------------------------

const _ADD = 0, _SUB = 1, _MUL = 2, _DIV = 3, _MAX = 4, _MIN = 5, _POW = 6

template<T> void _bin_gen(T * o, int so, T * a, int sa, T * b, int sb, int n, int op)
{
    if (op == _ADD)      for (let i = 0; i < n; i++) { *o = *a + *b; o += so; a += sa; b += sb }
    else if (op == _SUB) for (let i = 0; i < n; i++) { *o = *a - *b; o += so; a += sa; b += sb }
    else if (op == _MUL) for (let i = 0; i < n; i++) { *o = *a * *b; o += so; a += sa; b += sb }
    else if (op == _DIV) for (let i = 0; i < n; i++) { *o = *a / *b; o += so; a += sa; b += sb }
    else if (op == _MAX) for (let i = 0; i < n; i++) { *o = *a > *b ? *a : *b; o += so; a += sa; b += sb }
    else if (op == _MIN) for (let i = 0; i < n; i++) { *o = *a < *b ? *a : *b; o += so; a += sa; b += sb }
    else for (let i = 0; i < n; i++) { *o = (T)math.pow((float)*a, (float)*b); o += so; a += sa; b += sb }
}
template<T> void _bin_line(T * o, int so, T * a, int sa, T * b, int sb, int n, int op) => _bin_gen(o, so, a, sa, b, sb, n, op)
// float32 / float: 4 / 2 lanes at a time when o is contiguous and a, b are
// contiguous or one number (read from a splat copy that doesn't move)
void _bin_line(float32 * o, int so, float32 * a, int sa, float32 * b, int sb, int n, int op)
{
    int i = 0
    if (so == 1 && (sa == 1 || sa == 0) && (sb == 1 || sb == 0) && op <= _MIN)
    {
        f32x4 ca = *a, cb = *b
        let pa = sa ? a : (float32 *)&ca, pb = sb ? b : (float32 *)&cb
        let ia = 4 * sa, ib = 4 * sb
        let m = n - 3
        if (op == _ADD)      for (; i < m; i += 4) { *(f32x4 *)&o[i] = *(f32x4 *)pa + *(f32x4 *)pb; pa += ia; pb += ib }
        else if (op == _SUB) for (; i < m; i += 4) { *(f32x4 *)&o[i] = *(f32x4 *)pa - *(f32x4 *)pb; pa += ia; pb += ib }
        else if (op == _MUL) for (; i < m; i += 4) { *(f32x4 *)&o[i] = *(f32x4 *)pa * *(f32x4 *)pb; pa += ia; pb += ib }
        else if (op == _DIV) for (; i < m; i += 4) { *(f32x4 *)&o[i] = *(f32x4 *)pa / *(f32x4 *)pb; pa += ia; pb += ib }
        else if (op == _MAX) for (; i < m; i += 4) { *(f32x4 *)&o[i] = max(*(f32x4 *)pa, *(f32x4 *)pb); pa += ia; pb += ib }
        else                 for (; i < m; i += 4) { *(f32x4 *)&o[i] = min(*(f32x4 *)pa, *(f32x4 *)pb); pa += ia; pb += ib }
    }
    _bin_gen(o + i * so, so, a + i * sa, sa, b + i * sb, sb, n - i, op)
}
void _bin_line(float * o, int so, float * a, int sa, float * b, int sb, int n, int op)
{
    int i = 0
    if (so == 1 && (sa == 1 || sa == 0) && (sb == 1 || sb == 0) && op <= _MIN)
    {
        f64x2 ca = *a, cb = *b
        let pa = sa ? a : (float *)&ca, pb = sb ? b : (float *)&cb
        let ia = 2 * sa, ib = 2 * sb
        let m = n - 1
        if (op == _ADD)      for (; i < m; i += 2) { *(f64x2 *)&o[i] = *(f64x2 *)pa + *(f64x2 *)pb; pa += ia; pb += ib }
        else if (op == _SUB) for (; i < m; i += 2) { *(f64x2 *)&o[i] = *(f64x2 *)pa - *(f64x2 *)pb; pa += ia; pb += ib }
        else if (op == _MUL) for (; i < m; i += 2) { *(f64x2 *)&o[i] = *(f64x2 *)pa * *(f64x2 *)pb; pa += ia; pb += ib }
        else if (op == _DIV) for (; i < m; i += 2) { *(f64x2 *)&o[i] = *(f64x2 *)pa / *(f64x2 *)pb; pa += ia; pb += ib }
        else if (op == _MAX) for (; i < m; i += 2) { *(f64x2 *)&o[i] = max(*(f64x2 *)pa, *(f64x2 *)pb); pa += ia; pb += ib }
        else                 for (; i < m; i += 2) { *(f64x2 *)&o[i] = min(*(f64x2 *)pa, *(f64x2 *)pb); pa += ia; pb += ib }
    }
    _bin_gen(o + i * so, so, a + i * sa, sa, b + i * sb, sb, n - i, op)
}

// r = a op b (r already has the broadcast shape; r may be a itself)
template<T> void _bin_into(tensor<T> & r, const tensor<T> & a, const tensor<T> & b, int op)
{
    let w = _walk3(r, a, b, 3)
    for (let go = w.n > 0; go; go = _next(w))
        _bin_line(r.data + w.off[0], w.is[0], a.data + w.off[1], w.is[1], b.data + w.off[2], w.is[2], w.inner, op)
}
template<T> tensor<T> _bin(const tensor<T> & a, const tensor<T> & b, int op)
{
    int shape[MAX_DIMS]
    let r = _new(*a.data, _bshape(a.ndim, a.shape, b.ndim, b.shape, shape), shape)
    _bin_into(r, a, b, op)
    return r
}
template<T> tensor<T> _bin(const tensor<T> & a, T s, int op) => _bin(a, _scalar(&s), op)
template<T> tensor<T> _bin(T s, const tensor<T> & b, int op) => _bin(_scalar(&s), b, op)

template<T> tensor<T> operator+(const tensor<T> & a, const tensor<T> & b) => _bin(a, b, _ADD)
template<T> tensor<T> operator-(const tensor<T> & a, const tensor<T> & b) => _bin(a, b, _SUB)
template<T> tensor<T> operator*(const tensor<T> & a, const tensor<T> & b) => _bin(a, b, _MUL)
template<T> tensor<T> operator/(const tensor<T> & a, const tensor<T> & b) => _bin(a, b, _DIV)
template<T> tensor<T> operator+(const tensor<T> & a, T s) => _bin(a, s, _ADD)
template<T> tensor<T> operator-(const tensor<T> & a, T s) => _bin(a, s, _SUB)
template<T> tensor<T> operator*(const tensor<T> & a, T s) => _bin(a, s, _MUL)
template<T> tensor<T> operator/(const tensor<T> & a, T s) => _bin(a, s, _DIV)
template<T> tensor<T> operator+(T s, const tensor<T> & b) => _bin(s, b, _ADD)
template<T> tensor<T> operator-(T s, const tensor<T> & b) => _bin(s, b, _SUB)
template<T> tensor<T> operator*(T s, const tensor<T> & b) => _bin(s, b, _MUL)
template<T> tensor<T> operator/(T s, const tensor<T> & b) => _bin(s, b, _DIV)
template<T> void operator+=(tensor<T> & a, const tensor<T> & b) { _bin_into(a, a, b, _ADD) }   // in place (views write through)
template<T> void operator-=(tensor<T> & a, const tensor<T> & b) { _bin_into(a, a, b, _SUB) }
template<T> void operator*=(tensor<T> & a, const tensor<T> & b) { _bin_into(a, a, b, _MUL) }
template<T> void operator/=(tensor<T> & a, const tensor<T> & b) { _bin_into(a, a, b, _DIV) }
template<T> void operator+=(tensor<T> & a, T s) { _bin_into(a, a, _scalar(&s), _ADD) }
template<T> void operator-=(tensor<T> & a, T s) { _bin_into(a, a, _scalar(&s), _SUB) }
template<T> void operator*=(tensor<T> & a, T s) { _bin_into(a, a, _scalar(&s), _MUL) }
template<T> void operator/=(tensor<T> & a, T s) { _bin_into(a, a, _scalar(&s), _DIV) }
template<T> tensor<T> maximum(const tensor<T> & a, const tensor<T> & b) => _bin(a, b, _MAX)   // elementwise larger
template<T> tensor<T> minimum(const tensor<T> & a, const tensor<T> & b) => _bin(a, b, _MIN)
template<T> tensor<T> pow(const tensor<T> & a, const tensor<T> & b) => _bin(a, b, _POW)
template<T> tensor<T> pow(const tensor<T> & a, T p) { if (p == 2) return _bin(a, a, _MUL); return _bin(a, p, _POW) }

// unary ops
const _NEG = 0, _ABS = 1, _SQRT = 2, _RELU = 3, _SQUARE = 4, _EXP = 5, _LOG = 6, _SIN = 7, _COS = 8, _TANH = 9, _SIGMOID = 10

template<T> void _un_gen(T * o, int so, T * a, int sa, int n, int op)
{
    for (let i = 0; i < n; i++)
    {
        T x = *a
        if (op == _NEG) *o = -x
        else if (op == _ABS) *o = x < 0 ? -x : x
        else if (op == _SQRT) *o = (T)math.sqrt((float)x)
        else if (op == _RELU) *o = x > 0 ? x : 0
        else if (op == _SQUARE) *o = x * x
        else if (op == _EXP) *o = (T)math.exp((float)x)
        else if (op == _LOG) *o = (T)math.log((float)x)
        else if (op == _SIN) *o = (T)math.sin((float)x)
        else if (op == _COS) *o = (T)math.cos((float)x)
        else if (op == _TANH) *o = (T)math.tanh((float)x)
        else *o = (T)(1.0 / (1.0 + math.exp(-(float)x)))
        o += so; a += sa
    }
}
template<T> void _un_line(T * o, int so, T * a, int sa, int n, int op) => _un_gen(o, so, a, sa, n, op)
void _un_line(float32 * o, int so, float32 * a, int sa, int n, int op)
{
    int i = 0, m = n - 3
    if (so == 1 && sa == 1)
    {
        if (op == _NEG)         for (; i < m; i += 4) *(f32x4 *)&o[i] = -*(f32x4 *)&a[i]
        else if (op == _ABS)    for (; i < m; i += 4) *(f32x4 *)&o[i] = abs(*(f32x4 *)&a[i])
        else if (op == _SQRT)   for (; i < m; i += 4) *(f32x4 *)&o[i] = sqrt(*(f32x4 *)&a[i])
        else if (op == _RELU)   for (; i < m; i += 4) *(f32x4 *)&o[i] = max(*(f32x4 *)&a[i], 0.0)
        else if (op == _SQUARE) for (; i < m; i += 4) *(f32x4 *)&o[i] = *(f32x4 *)&a[i] * *(f32x4 *)&a[i]
    }
    _un_gen(o + i * so, so, a + i * sa, sa, n - i, op)
}
void _un_line(float * o, int so, float * a, int sa, int n, int op)
{
    int i = 0, m = n - 1
    if (so == 1 && sa == 1)
    {
        if (op == _NEG)         for (; i < m; i += 2) *(f64x2 *)&o[i] = -*(f64x2 *)&a[i]
        else if (op == _ABS)    for (; i < m; i += 2) *(f64x2 *)&o[i] = abs(*(f64x2 *)&a[i])
        else if (op == _SQRT)   for (; i < m; i += 2) *(f64x2 *)&o[i] = sqrt(*(f64x2 *)&a[i])
        else if (op == _RELU)   for (; i < m; i += 2) *(f64x2 *)&o[i] = max(*(f64x2 *)&a[i], 0.0)
        else if (op == _SQUARE) for (; i < m; i += 2) *(f64x2 *)&o[i] = *(f64x2 *)&a[i] * *(f64x2 *)&a[i]
    }
    _un_gen(o + i * so, so, a + i * sa, sa, n - i, op)
}
template<T> tensor<T> _un(const tensor<T> & a, int op)
{
    let r = empty_like(a)
    let w = _walk3(r, a, a, 2)
    for (let go = w.n > 0; go; go = _next(w)) _un_line(r.data + w.off[0], w.is[0], a.data + w.off[1], w.is[1], w.inner, op)
    return r
}
template<T> tensor<T> operator-(const tensor<T> & a) => _un(a, _NEG)
template<T> tensor<T> abs(const tensor<T> & a) => _un(a, _ABS)
template<T> tensor<T> sqrt(const tensor<T> & a) => _un(a, _SQRT)
template<T> tensor<T> relu(const tensor<T> & a) => _un(a, _RELU)
template<T> tensor<T> square(const tensor<T> & a) => _un(a, _SQUARE)
template<T> tensor<T> exp(const tensor<T> & a) => _un(a, _EXP)
template<T> tensor<T> log(const tensor<T> & a) => _un(a, _LOG)
template<T> tensor<T> sin(const tensor<T> & a) => _un(a, _SIN)
template<T> tensor<T> cos(const tensor<T> & a) => _un(a, _COS)
template<T> tensor<T> tanh(const tensor<T> & a) => _un(a, _TANH)
template<T> tensor<T> sigmoid(const tensor<T> & a) => _un(a, _SIGMOID)
template<T> tensor<T> clamp(const tensor<T> & a, T lo, T hi) { let r = _bin(a, lo, _MAX); _bin_into(r, r, _scalar(&hi), _MIN); return r }
// f(x) for every element: any function T -> T (a call each: the named ops are faster)
template<T> tensor<T> map(const tensor<T> & a, fn(T) -> T f)
{
    let r = empty_like(a)
    let w = _walk3(r, a, a, 2)
    for (let go = w.n > 0; go; go = _next(w))
    {
        let o = r.data + w.off[0], x = a.data + w.off[1]
        for (let i in 0..w.inner) { *o = f(*x); o += w.is[0]; x += w.is[1] }
    }
    return r
}

// copies and conversions (any element type to any other)
template<T, U> void _cvt_into(tensor<T> & r, const tensor<U> & a)
{
    let w = _walk3(r, a, a, 2)
    for (let go = w.n > 0; go; go = _next(w))
    {
        let o = r.data + w.off[0], x = a.data + w.off[1]
        let so = w.is[0], sx = w.is[1]
        if (so == 1 && sx == 1 && sizeof(T) == sizeof(U) && (T)1.5 == (U)1.5) memcpy((char *)o, (char *)x, w.inner * sizeof(T))
        else for (let i in 0..w.inner) { *o = (T)*x; o += so; x += sx }
    }
}
// dst's elements become src's (broadcast to dst's shape): writes through views
template<T, U> void assign(tensor<T> & dst, const tensor<U> & src) { _cvt_into(dst, src) }
template<T> void fill(tensor<T> & t, T v) { _cvt_into(t, _scalar(&v)) }   // every element v
// a converted copy, typed like tag: cast(t, (int8)0)
template<T, U> tensor<U> cast(const tensor<T> & t, U tag) { let r = _new(tag, t.ndim, t.shape); _cvt_into(r, t); return r }
template<T> tensor<float> to_float(const tensor<T> & t) => cast(t, 0.0)
template<T> tensor<float32> to_float32(const tensor<T> & t) => cast(t, (float32)0)
template<T> tensor<int> to_int(const tensor<T> & t) => cast(t, 0)             // toward zero

// ---- comparisons: masks -----------------------------------------------------------

const _LT = 0, _LE = 1, _GT = 2, _GE = 3, _EQ = 4, _NE = 5

template<T> tensor<bool> _cmp(const tensor<T> & a, const tensor<T> & b, int op)
{
    int shape[MAX_DIMS]
    let r = _new(false, _bshape(a.ndim, a.shape, b.ndim, b.shape, shape), shape)
    let w = _walk3(r, a, b, 3)
    for (let go = w.n > 0; go; go = _next(w))
    {
        let o = r.data + w.off[0], x = a.data + w.off[1], y = b.data + w.off[2]
        let so = w.is[0], sx = w.is[1], sy = w.is[2]
        for (let i in 0..w.inner)
        {
            if (op == _LT) *o = *x < *y
            else if (op == _LE) *o = *x <= *y
            else if (op == _GT) *o = *x > *y
            else if (op == _GE) *o = *x >= *y
            else if (op == _EQ) *o = *x == *y
            else *o = *x != *y
            o += so; x += sx; y += sy
        }
    }
    return r
}
template<T> tensor<bool> operator<(const tensor<T> & a, const tensor<T> & b) => _cmp(a, b, _LT)
template<T> tensor<bool> operator<=(const tensor<T> & a, const tensor<T> & b) => _cmp(a, b, _LE)
template<T> tensor<bool> operator>(const tensor<T> & a, const tensor<T> & b) => _cmp(a, b, _GT)
template<T> tensor<bool> operator>=(const tensor<T> & a, const tensor<T> & b) => _cmp(a, b, _GE)
template<T> tensor<bool> operator==(const tensor<T> & a, const tensor<T> & b) => _cmp(a, b, _EQ)
template<T> tensor<bool> operator!=(const tensor<T> & a, const tensor<T> & b) => _cmp(a, b, _NE)
template<T> tensor<bool> operator<(const tensor<T> & a, T s) => _cmp(a, _scalar(&s), _LT)
template<T> tensor<bool> operator<=(const tensor<T> & a, T s) => _cmp(a, _scalar(&s), _LE)
template<T> tensor<bool> operator>(const tensor<T> & a, T s) => _cmp(a, _scalar(&s), _GT)
template<T> tensor<bool> operator>=(const tensor<T> & a, T s) => _cmp(a, _scalar(&s), _GE)
template<T> tensor<bool> operator==(const tensor<T> & a, T s) => _cmp(a, _scalar(&s), _EQ)
template<T> tensor<bool> operator!=(const tensor<T> & a, T s) => _cmp(a, _scalar(&s), _NE)
// a's element where m is true, else b's (all three broadcast)
template<T> tensor<T> where(const tensor<bool> & m, const tensor<T> & a, const tensor<T> & b)
{
    int s1[MAX_DIMS], shape[MAX_DIMS]
    let nd1 = _bshape(a.ndim, a.shape, b.ndim, b.shape, s1)
    let r = _new(*a.data, _bshape(m.ndim, m.shape, nd1, s1, shape), shape)
    assign(r, b)
    let w = _walk3(r, m, a, 3)
    for (let go = w.n > 0; go; go = _next(w))
    {
        let o = r.data + w.off[0], x = m.data + w.off[1], y = a.data + w.off[2]
        for (let i in 0..w.inner) { if (*x) *o = *y; o += w.is[0]; x += w.is[1]; y += w.is[2] }
    }
    return r
}
template<T> tensor<T> where(const tensor<bool> & m, const tensor<T> & a, T b) => where(m, a, _scalar(&b))
template<T> int count_nonzero(const tensor<T> & t)
{
    int n = 0
    let w = _walk3(t, t, t, 1)
    for (let go = w.n > 0; go; go = _next(w))
    {
        let x = t.data + w.off[0]
        for (let i in 0..w.inner) { if (*x != 0) n++; x += w.is[0] }
    }
    return n
}
template<T> bool any(const tensor<T> & t) => count_nonzero(t) > 0        // some element is nonzero / true
template<T> bool all(const tensor<T> & t) => count_nonzero(t) == t.size  // every one is
// same shape and the same elements
template<T> bool equal(const tensor<T> & a, const tensor<T> & b)
{
    if (a.ndim != b.ndim) return false
    for (let i in 0..a.ndim) if (a.shape[i] != b.shape[i]) return false
    return all(_cmp(a, b, _EQ))
}
// |a - b| <= atol + rtol * |b| everywhere (shapes broadcast)
template<T> bool allclose(const tensor<T> & a, const tensor<T> & b, float rtol = 1e-5, float atol = 1e-8)
{
    let d = abs(a - b)
    let lim = abs(b) * (T)rtol + (T)atol
    return all(d <= lim)
}

// ---- reductions --------------------------------------------------------------------

const _SUM = 0, _PROD = 1, _RMAX = 2, _RMIN = 3

// so == 0: fold the line into *o; else o[i] = o[i] op a[i] (reducing an outer dim)
template<T> void _red_gen(T * o, int so, T * a, int sa, int n, int op)
{
    if (so == 0)
    {
        T acc = *o
        if (op == _SUM)       for (let i = 0; i < n; i++) { acc += *a; a += sa }
        else if (op == _PROD) for (let i = 0; i < n; i++) { acc *= *a; a += sa }
        else if (op == _RMAX) for (let i = 0; i < n; i++) { if (*a > acc) acc = *a; a += sa }
        else                  for (let i = 0; i < n; i++) { if (*a < acc) acc = *a; a += sa }
        *o = acc
        return
    }
    if (op == _SUM)       for (let i = 0; i < n; i++) { *o += *a; o += so; a += sa }
    else if (op == _PROD) for (let i = 0; i < n; i++) { *o *= *a; o += so; a += sa }
    else if (op == _RMAX) for (let i = 0; i < n; i++) { if (*a > *o) *o = *a; o += so; a += sa }
    else                  for (let i = 0; i < n; i++) { if (*a < *o) *o = *a; o += so; a += sa }
}
template<T> void _red_line(T * o, int so, T * a, int sa, int n, int op) => _red_gen(o, so, a, sa, n, op)
void _red_line(float32 * o, int so, float32 * a, int sa, int n, int op)
{
    int i = 0
    if (sa == 1 && so == 0 && op != _PROD && n >= 16)
    {
        f32x4 c0 = *a, c1 = c0, c2 = c0, c3 = c0
        if (op == _SUM) { c0 = 0.0; c1 = 0.0; c2 = 0.0; c3 = 0.0 }
        for (; i + 16 <= n; i += 16)
        {
            let x0 = *(f32x4 *)&a[i], x1 = *(f32x4 *)&a[i + 4], x2 = *(f32x4 *)&a[i + 8], x3 = *(f32x4 *)&a[i + 12]
            if (op == _SUM) { c0 += x0; c1 += x1; c2 += x2; c3 += x3 }
            else if (op == _RMAX) { c0 = select(x0 > c0, x0, c0); c1 = select(x1 > c1, x1, c1); c2 = select(x2 > c2, x2, c2); c3 = select(x3 > c3, x3, c3) }
            else { c0 = select(x0 < c0, x0, c0); c1 = select(x1 < c1, x1, c1); c2 = select(x2 < c2, x2, c2); c3 = select(x3 < c3, x3, c3) }
        }
        if (op == _SUM) { c0 += c1 + c2 + c3; *o += c0.x + c0.y + c0.z + c0.w }
        else
        {
            float32 lanes[16]
            *(f32x4 *)&lanes[0] = c0; *(f32x4 *)&lanes[4] = c1; *(f32x4 *)&lanes[8] = c2; *(f32x4 *)&lanes[12] = c3
            _red_gen(o, 0, lanes, 1, 16, op)
        }
    }
    else if (sa == 1 && so == 1 && op != _PROD)
        for (; i + 4 <= n; i += 4)
        {
            let x = *(f32x4 *)&a[i]
            let p = (f32x4 *)&o[i]
            if (op == _SUM) *p += x
            else if (op == _RMAX) *p = select(x > *p, x, *p)
            else *p = select(x < *p, x, *p)
        }
    _red_gen(o + i * so, so, a + i, sa, n - i, op)
}
void _red_line(float * o, int so, float * a, int sa, int n, int op)
{
    int i = 0
    if (sa == 1 && so == 0 && op != _PROD && n >= 8)
    {
        f64x2 c0 = *a, c1 = c0, c2 = c0, c3 = c0
        if (op == _SUM) { c0 = 0.0; c1 = 0.0; c2 = 0.0; c3 = 0.0 }
        for (; i + 8 <= n; i += 8)
        {
            let x0 = *(f64x2 *)&a[i], x1 = *(f64x2 *)&a[i + 2], x2 = *(f64x2 *)&a[i + 4], x3 = *(f64x2 *)&a[i + 6]
            if (op == _SUM) { c0 += x0; c1 += x1; c2 += x2; c3 += x3 }
            else if (op == _RMAX) { c0 = select(x0 > c0, x0, c0); c1 = select(x1 > c1, x1, c1); c2 = select(x2 > c2, x2, c2); c3 = select(x3 > c3, x3, c3) }
            else { c0 = select(x0 < c0, x0, c0); c1 = select(x1 < c1, x1, c1); c2 = select(x2 < c2, x2, c2); c3 = select(x3 < c3, x3, c3) }
        }
        if (op == _SUM) { c0 += c1 + c2 + c3; *o += c0.x + c0.y }
        else
        {
            float lanes[8]
            *(f64x2 *)&lanes[0] = c0; *(f64x2 *)&lanes[2] = c1; *(f64x2 *)&lanes[4] = c2; *(f64x2 *)&lanes[6] = c3
            _red_gen(o, 0, lanes, 1, 8, op)
        }
    }
    else if (sa == 1 && so == 1 && op != _PROD)
        for (; i + 2 <= n; i += 2)
        {
            let x = *(f64x2 *)&a[i]
            let p = (f64x2 *)&o[i]
            if (op == _SUM) *p += x
            else if (op == _RMAX) *p = select(x > *p, x, *p)
            else *p = select(x < *p, x, *p)
        }
    _red_gen(o + i * so, so, a + i, sa, n - i, op)
}
template<T> T _reduce(const tensor<T> & t, int op)
{
    if (t.size == 0 && op >= _RMAX) __panic("nums: max / min of an empty tensor")
    T acc = op == _SUM ? 0 : (op == _PROD ? 1 : *t.data)
    let w = _walk3(t, t, t, 1)
    for (let go = w.n > 0; go; go = _next(w)) _red_line(&acc, 0, t.data + w.off[0], w.is[0], w.inner, op)
    return acc
}
template<T> tensor<T> _reduce(const tensor<T> & t, int dim, bool keepdim, int op)
{
    dim = _dim(t.ndim, dim)
    if (t.shape[dim] == 0 && op >= _RMAX) __panic("nums: max / min over an empty dimension")
    int shape[MAX_DIMS]
    for (let i in 0..t.ndim) shape[i] = t.shape[i]
    shape[dim] = 1
    let r = _new(*t.data, t.ndim, shape)
    if (op == _PROD) fill(r, 1)
    else if (op >= _RMAX) { let first = select(t, dim, 0); let rv = squeeze(r, dim); assign(rv, first) }
    // walk t's shape: r is broadcast along dim (stride 0), so each line folds into it
    _walk w = {}
    int st[_ST]
    _bcast(r.ndim, r.shape, r.strides, t.ndim, t.shape, st)
    _bcast(t.ndim, t.shape, t.strides, t.ndim, t.shape, st + MAX_DIMS)
    _walk_init(w, t.ndim, t.shape, 2, st)
    for (let go = w.n > 0; go; go = _next(w)) _red_line(r.data + w.off[0], w.is[0], t.data + w.off[1], w.is[1], w.inner, op)
    if (keepdim) return r
    return squeeze(r, dim)
}
template<T> T sum(const tensor<T> & t) => _reduce(t, _SUM)            // of every element
template<T> T prod(const tensor<T> & t) => _reduce(t, _PROD)
template<T> T max(const tensor<T> & t) => _reduce(t, _RMAX)
template<T> T min(const tensor<T> & t) => _reduce(t, _RMIN)
template<T> float mean(const tensor<T> & t) => (float)_reduce(t, _SUM) / t.size
template<T> float var(const tensor<T> & t)                             // population variance
{
    let m = mean(t)
    float s = 0
    let c = contiguous(t)
    for (let i in 0..c.size) { let d = (float)c.data[i] - m; s += d * d }
    return s / c.size
}
template<T> float std(const tensor<T> & t) => math.sqrt(var(t))
template<T> float norm(const tensor<T> & t) { let s = square(t); return math.sqrt((float)sum(s)) }   // euclidean (frobenius)
template<T> tensor<T> sum(const tensor<T> & t, int dim, bool keepdim = false) => _reduce(t, dim, keepdim, _SUM)   // along dim
template<T> tensor<T> prod(const tensor<T> & t, int dim, bool keepdim = false) => _reduce(t, dim, keepdim, _PROD)
template<T> tensor<T> max(const tensor<T> & t, int dim, bool keepdim = false) => _reduce(t, dim, keepdim, _RMAX)
template<T> tensor<T> min(const tensor<T> & t, int dim, bool keepdim = false) => _reduce(t, dim, keepdim, _RMIN)
template<T> tensor<T> mean(const tensor<T> & t, int dim, bool keepdim = false)
{
    let r = _reduce(t, dim, keepdim, _SUM)
    r /= (T)t.shape[_dim(t.ndim, dim)]
    return r
}
template<T> tensor<T> var(const tensor<T> & t, int dim, bool keepdim = false)
{
    let m = mean(t, dim, true)
    let d = t - m
    d *= d
    return mean(d, dim, keepdim)
}
template<T> tensor<T> std(const tensor<T> & t, int dim, bool keepdim = false) { let v = var(t, dim, keepdim); return sqrt(v) }
// the flat (row-major) index of the largest / smallest element
template<T> int _argbest(const T * p, int n, int s, bool big)
{
    int best = 0
    for (let i = 1; i < n; i++) if (big ? p[i * s] > p[best * s] : p[i * s] < p[best * s]) best = i
    return best
}
template<T> int argmax(const tensor<T> & t) { let c = contiguous(t); return _argbest(c.data, c.size, 1, true) }
template<T> int argmin(const tensor<T> & t) { let c = contiguous(t); return _argbest(c.data, c.size, 1, false) }
template<T> tensor<int> _argdim(const tensor<T> & t, int dim, bool keepdim, bool big)
{
    dim = _dim(t.ndim, dim)
    let first = select(t, dim, 0)
    let r = _new(0, first.ndim, first.shape)
    let w = _walk3(first, first, first, 1)
    int k = 0
    for (let go = w.n > 0; go; go = _next(w))
        for (let i in 0..w.inner) { r.data[k] = _argbest(first.data + w.off[0] + i * w.is[0], t.shape[dim], t.strides[dim], big); k++ }
    if (keepdim) return unsqueeze(r, dim)
    return r
}
template<T> tensor<int> argmax(const tensor<T> & t, int dim, bool keepdim = false) => _argdim(t, dim, keepdim, true)
template<T> tensor<int> argmin(const tensor<T> & t, int dim, bool keepdim = false) => _argdim(t, dim, keepdim, false)

// ---- element access ---------------------------------------------------------------

// t.at(i, j, ..) = x: the element itself (negative indexes count from the end)
template<T> T & at(const tensor<T> & t, ...idx)
{
    if (idx.len != t.ndim) __panic(f"nums.at: {idx.len} indexes for a {t.ndim}-d tensor")
    int off = 0
    for (let d in 0..idx.len)
    {
        int i = idx.values[d]
        let k = i < 0 ? i + t.shape[d] : i
        if (k < 0 || k >= t.shape[d]) __panic(f"nums: index {i} out of range for dimension {d} of size {t.shape[d]}")
        off += k * t.strides[d]
    }
    return t.data[off]
}
template<T> T item(const tensor<T> & t)   // the one element of a size-1 tensor
{
    if (t.size != 1) __panic(f"nums.item: the tensor has {t.size} elements, not 1")
    return *t.data
}

// ---- matmul ------------------------------------------------------------------------

int _threads = 0
void set_threads(int n) { _threads = n }   // matmul threads: 0 = one per cpu, 1 = no threads
int cpu_count()
{
    if (__windows())
    {
        byte info[64]
        __wincall("GetSystemInfo", info)
        return max(1, (int)*(uint32 *)&info[32])
    }
    byte mask[128]
    let n = syscall(204, 0, 128, mask)   // sched_getaffinity
    int c = 0
    for (let i = 0; i < n; i++) for (let b = mask[i]; b; b &= b - 1) c++
    return max(1, c)
}

// C (m x n) += A (m x k) @ B (k x n), every one contiguous: rows r0..r1 of C
template<T> void _gemm_rows(T * A, T * B, T * C, int n, int k, int r0, int r1)
{
    const KC = 256
    for (let p0 = 0; p0 < k; p0 += KC)
    {
        let p1 = p0 + KC < k ? p0 + KC : k
        for (let i = r0; i < r1; i++)
        {
            let c = C + i * n
            for (let p = p0; p < p1; p++)
            {
                T x = A[i * k + p]
                let b = B + p * n
                for (let j in 0..n) c[j] += x * b[j]
            }
        }
    }
}
// float32: a 4 x 8 block of C lives in 8 registers while k runs, over 256 x 256 panels of B
void _gemm_rows(float32 * A, float32 * B, float32 * C, int n, int k, int r0, int r1)
{
    const KC = 256, NC = 256
    for (let p0 = 0; p0 < k; p0 += KC)
    {
        let p1 = p0 + KC < k ? p0 + KC : k
        for (let j0 = 0; j0 < n; j0 += NC)
        {
            let j1 = j0 + NC < n ? j0 + NC : n
            let i = r0
            for (; i + 4 <= r1; i += 4)
            {
                let a0 = A + i * k, a1 = a0 + k, a2 = a1 + k, a3 = a2 + k
                let j = j0
                for (; j + 8 <= j1; j += 8)
                {
                    f32x4 c00 = 0.0, c01 = 0.0, c10 = 0.0, c11 = 0.0, c20 = 0.0, c21 = 0.0, c30 = 0.0, c31 = 0.0
                    let b = B + p0 * n + j
                    for (let p = p0; p < p1; p++)
                    {
                        let b0 = *(f32x4 *)b, b1 = *(f32x4 *)(b + 4)
                        f32x4 x = a0[p]
                        c00 += x * b0; c01 += x * b1
                        x = a1[p]
                        c10 += x * b0; c11 += x * b1
                        x = a2[p]
                        c20 += x * b0; c21 += x * b1
                        x = a3[p]
                        c30 += x * b0; c31 += x * b1
                        b += n
                    }
                    let c = C + i * n + j
                    *(f32x4 *)c += c00; *(f32x4 *)(c + 4) += c01; c += n
                    *(f32x4 *)c += c10; *(f32x4 *)(c + 4) += c11; c += n
                    *(f32x4 *)c += c20; *(f32x4 *)(c + 4) += c21; c += n
                    *(f32x4 *)c += c30; *(f32x4 *)(c + 4) += c31
                }
                for (; j < j1; j++)
                    for (let p = p0; p < p1; p++)
                    {
                        let y = B[p * n + j]
                        C[i * n + j] += a0[p] * y; C[(i + 1) * n + j] += a1[p] * y
                        C[(i + 2) * n + j] += a2[p] * y; C[(i + 3) * n + j] += a3[p] * y
                    }
            }
            for (; i < r1; i++)   // leftover rows: one at a time
                for (let p = p0; p < p1; p++)
                {
                    float32 x = A[i * k + p]
                    f32x4 xv = x
                    let b = B + p * n, c = C + i * n
                    let j = j0
                    for (; j + 4 <= j1; j += 4) *(f32x4 *)&c[j] += xv * *(f32x4 *)&b[j]
                    for (; j < j1; j++) c[j] += x * b[j]
                }
        }
    }
}
// float: the same with a 4 x 4 block in 8 f64x2 registers
void _gemm_rows(float * A, float * B, float * C, int n, int k, int r0, int r1)
{
    const KC = 256, NC = 128
    for (let p0 = 0; p0 < k; p0 += KC)
    {
        let p1 = p0 + KC < k ? p0 + KC : k
        for (let j0 = 0; j0 < n; j0 += NC)
        {
            let j1 = j0 + NC < n ? j0 + NC : n
            let i = r0
            for (; i + 4 <= r1; i += 4)
            {
                let a0 = A + i * k, a1 = a0 + k, a2 = a1 + k, a3 = a2 + k
                let j = j0
                for (; j + 4 <= j1; j += 4)
                {
                    f64x2 c00 = 0.0, c01 = 0.0, c10 = 0.0, c11 = 0.0, c20 = 0.0, c21 = 0.0, c30 = 0.0, c31 = 0.0
                    let b = B + p0 * n + j
                    for (let p = p0; p < p1; p++)
                    {
                        let b0 = *(f64x2 *)b, b1 = *(f64x2 *)(b + 2)
                        f64x2 x = a0[p]
                        c00 += x * b0; c01 += x * b1
                        x = a1[p]
                        c10 += x * b0; c11 += x * b1
                        x = a2[p]
                        c20 += x * b0; c21 += x * b1
                        x = a3[p]
                        c30 += x * b0; c31 += x * b1
                        b += n
                    }
                    let c = C + i * n + j
                    *(f64x2 *)c += c00; *(f64x2 *)(c + 2) += c01; c += n
                    *(f64x2 *)c += c10; *(f64x2 *)(c + 2) += c11; c += n
                    *(f64x2 *)c += c20; *(f64x2 *)(c + 2) += c21; c += n
                    *(f64x2 *)c += c30; *(f64x2 *)(c + 2) += c31
                }
                for (; j < j1; j++)
                    for (let p = p0; p < p1; p++)
                    {
                        let y = B[p * n + j]
                        C[i * n + j] += a0[p] * y; C[(i + 1) * n + j] += a1[p] * y
                        C[(i + 2) * n + j] += a2[p] * y; C[(i + 3) * n + j] += a3[p] * y
                    }
            }
            for (; i < r1; i++)
                for (let p = p0; p < p1; p++)
                {
                    float x = A[i * k + p]
                    f64x2 xv = x
                    let b = B + p * n, c = C + i * n
                    let j = j0
                    for (; j + 2 <= j1; j += 2) *(f64x2 *)&c[j] += xv * *(f64x2 *)&b[j]
                    for (; j < j1; j++) c[j] += x * b[j]
                }
        }
    }
}

// a thread's share of one matmul
struct _gemm_job { char * A; char * B; char * C; int n; int k; int r0; int r1; int esize }
void _gemm_worker(int arg)
{
    let j = (_gemm_job *)arg
    if (j->esize == 4) _gemm_rows((float32 *)j->A, (float32 *)j->B, (float32 *)j->C, j->n, j->k, j->r0, j->r1)
    else _gemm_rows((float *)j->A, (float *)j->B, (float *)j->C, j->n, j->k, j->r0, j->r1)
}
template<T> void _gemm(T * A, T * B, T * C, int m, int n, int k) => _gemm_rows(A, B, C, n, k, 0, m)
void _gemm_par(char * A, char * B, char * C, int m, int n, int k, int esize)
{
    let nt = _threads ? _threads : cpu_count()
    let work = m * n * k
    if (nt > m / 8) nt = m / 8               // at least 8 rows each
    if (work < (1 << 21) || nt < 2) nt = 1   // small: threads cost more than they save
    if (nt > 64) nt = 64
    _gemm_job jobs[64]
    thread.thread ts[64]
    let rows = (m / nt + 3) / 4 * 4
    for (let t in 0..nt)
    {
        jobs[t] = _gemm_job{A, B, C, n, k, t * rows, t == nt - 1 ? m : (t + 1) * rows, esize}
        if (jobs[t].r1 > m) jobs[t].r1 = m
        if (t) ts[t] = thread.spawn(_gemm_worker, (int)&jobs[t])
    }
    _gemm_worker((int)&jobs[0])
    for (let t = 1; t < nt; t++) ts[t].join()
}
void _gemm(float32 * A, float32 * B, float32 * C, int m, int n, int k) { _gemm_par((char *)A, (char *)B, (char *)C, m, n, k, 4) }
void _gemm(float * A, float * B, float * C, int m, int n, int k) { _gemm_par((char *)A, (char *)B, (char *)C, m, n, k, 8) }

// matrix product, numpy's rules: 1-d x 1-d is a 0-d tensor, a 1-d operand is a
// row / column vector, leading dimensions broadcast as batches
template<T> tensor<T> matmul(const tensor<T> & a, const tensor<T> & b)
{
    if (!a.ndim || !b.ndim) __panic("nums.matmul: needs at least 1-d tensors")
    let ac = contiguous(a), bc = contiguous(b)
    if (a.ndim == 1) ac = unsqueeze(ac, 0)
    if (b.ndim == 1) bc = unsqueeze(bc, 1)
    let m = ac.shape[ac.ndim - 2], k = ac.shape[ac.ndim - 1], n = bc.shape[bc.ndim - 1]
    if (bc.shape[bc.ndim - 2] != k)
        __panic(f"nums.matmul: {shape_str(a)} @ {shape_str(b)}: inner sizes {k} and {bc.shape[bc.ndim - 2]} differ")
    // the batch dims: views of the leading dims (their strides step whole matrices)
    let ab = share(ac), bb = share(bc)
    ab.ndim -= 2; bb.ndim -= 2
    int shape[MAX_DIMS]
    let nb = _bshape(ab.ndim, ab.shape, bb.ndim, bb.shape, shape)
    shape[nb] = m; shape[nb + 1] = n
    let r = _new(*a.data, nb + 2, shape)
    let rb = share(r)
    rb.ndim = nb
    let w = _walk3(rb, ab, bb, 3)
    for (let go = w.n > 0; go; go = _next(w))
        for (let i in 0..w.inner)
            _gemm(ac.data + w.off[1] + i * w.is[1], bc.data + w.off[2] + i * w.is[2], r.data + w.off[0] + i * w.is[0], m, n, k)
    // drop the dimensions the 1-d operands added
    if (b.ndim == 1) r = squeeze(r, -1)
    if (a.ndim == 1) r = squeeze(r, -2 + (b.ndim == 1))
    return r
}
template<T> tensor<T> operator@(const tensor<T> & a, const tensor<T> & b) => matmul(a, b)
template<T> T dot(const tensor<T> & a, const tensor<T> & b)            // sum(a * b) of two 1-d tensors
{
    if (a.ndim != 1 || b.ndim != 1 || a.size != b.size) __panic("nums.dot: needs two 1-d tensors of the same size")
    let p = a * b
    return sum(p)
}
template<T> tensor<T> outer(const tensor<T> & a, const tensor<T> & b) // a[i] * b[j]
{
    let x = unsqueeze(a, 1), y = unsqueeze(b, 0)
    return x * y
}

// ---- printing: numpy style, aligned, big tensors summarized with ... ----------------

struct _buf { char * p; int n; int cap }
void _put(_buf & b, const char * s)
{
    let k = len(s)
    if (b.n + k + 1 > b.cap) { b.cap = (b.n + k + 1) * 2; b.p = (char *)realloc(b.p, b.cap) }
    memcpy(b.p + b.n, (char *)s, k)
    b.n += k
    b.p[b.n] = 0
}
char * _fmt(float v) => f"{v:.4}"
char * _fmt(float32 v) => f"{(float)v:.4}"
template<T> char * _fmt(T v) => f"{v}"
// shown indexes of a dimension of size n: all of them, or 3 ... 3 when summarizing
bool _shown(int i, int n, bool summ) => !summ || n <= 6 || i < 3 || i >= n - 3
template<T> int _width(const tensor<T> & t, int d, int off, bool summ)
{
    int w = 0
    if (t.ndim == 0) { let s = _fmt(*t.data); w = len(s); free(s); return w }
    for (let i in 0..t.shape[d])
    {
        if (!_shown(i, t.shape[d], summ)) continue
        int x = 0
        let o = off + i * t.strides[d]
        if (d == t.ndim - 1) { let s = _fmt(t.data[o]); x = len(s); free(s) }
        else x = _width(t, d + 1, o, summ)
        if (x > w) w = x
    }
    return w
}
template<T> void _show(_buf & b, const tensor<T> & t, int d, int off, int w, bool summ)
{
    _put(b, "[")
    let n = t.shape[d]
    let leaf = d == t.ndim - 1
    for (let i in 0..n)
    {
        let hidden = !_shown(i, n, summ)
        if (hidden && i != 3) continue
        if (i)   // ", " between numbers; rows go on new lines (a blank one per extra dimension)
        {
            _put(b, leaf ? ", " : ",")
            for (let k = d + 1; k < t.ndim; k++) _put(b, "\n")
            for (let k = 0; !leaf && k <= d; k++) _put(b, " ")
        }
        if (hidden) { _put(b, "..."); continue }
        let o = off + i * t.strides[d]
        if (!leaf) { _show(b, t, d + 1, o, w, summ); continue }
        let s = _fmt(t.data[o])
        for (let k = len(s); k < w; k++) _put(b, " ")
        _put(b, s)
        free(s)
    }
    _put(b, "]")
}
template<T> char * __str__(const tensor<T> & t)
{
    if (t.ndim == 0) return _fmt(*t.data)
    _buf b = {}
    let summ = t.size > 1000
    _show(b, t, 0, 0, _width(t, 0, 0, summ), summ)
    return b.p
}
