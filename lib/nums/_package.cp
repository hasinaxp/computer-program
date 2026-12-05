// ============================================================================
//  nums - numerical computing (numpy / pytorch style)         import "nums"
//
//      let a = nums.arange(6.0).reshape(2, 3)
//      let b = nums.randn(3, 4)
//      println(a @ b, (a * 2.0 + 1.0).sum(1))
//
//  tensor        nums.tensor<T>: n-d arrays, broadcasting, views, SIMD
//                kernels, threaded matmul (cpc --manual nums.tensor)
//
//  everything in nums.tensor is also nums.<name>.
// ============================================================================

from "tensor" import tensor, zeros, ones, full, empty_like, zeros_like, ones_like, full_like
from "tensor" import arange, linspace, eye, array, from_ptr, rand, randn, share, clone, contiguous
from "tensor" import reshape, flatten, transpose, permute, slice, select, unsqueeze, squeeze, expand
from "tensor" import is_contiguous, numel, shape_str, at, item, fill, assign, map, cast, to_float, to_float32, to_int
from "tensor" import abs, sqrt, exp, log, sin, cos, tanh, sigmoid, relu, square, pow, clamp, maximum, minimum
from "tensor" import where, count_nonzero, any, all, equal, allclose
from "tensor" import sum, prod, mean, max, min, var, std, norm, argmax, argmin
from "tensor" import matmul, dot, outer, set_threads, cpu_count, MAX_DIMS
