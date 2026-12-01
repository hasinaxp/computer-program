# Benchmark results: cpc vs gcc

- date: 2026-12-02 00:57
- commit: `edd2108 improveing _on_destory support (+ uncommitted changes)`
- cpu: 12th Gen Intel(R) Core(TM) i7-12700H (20 threads), Linux-6.18.58.1-microsoft-standard-WSL2-x86_64-with-glibc2.29
- gcc: gcc (Ubuntu 9.4.0-1ubuntu1~20.04.2) 9.4.0
- runs per binary: 5 (times are the best run; the median is in the detail table)
- every binary printed the same output as gcc -O2

## Summary

- vs gcc -O0: geometric mean **0.50x** the time (50% faster)
- vs gcc -O1: geometric mean **1.00x** the time (0% slower)
- vs gcc -O2: geometric mean **1.13x** the time (13% slower)
- peak memory vs gcc -O2: geometric mean **0.91x**
- binary size vs gcc -O2: geometric mean **1.61x** (cpc binaries are static, gcc's link libc dynamically)

## Wall time (seconds, best of 5)

| benchmark | cpc | gcc -O0 | gcc -O1 | gcc -O2 | cpc / gcc -O2 |
|---|---:|---:|---:|---:|---:|
| binary_trees | **0.553** | 1.064 | 0.961 | 0.939 | 0.59x |
| dijkstra | 0.919 | 1.408 | **0.824** | 0.853 | 1.08x |
| expr | 0.933 | 1.174 | 1.032 | **0.782** | 1.19x |
| fib | 0.091 | 0.158 | 0.159 | **0.083** | 1.10x |
| hashmap | 0.392 | 0.519 | 0.377 | **0.326** | 1.20x |
| kmeans | 0.347 | 0.816 | 0.292 | **0.209** | 1.66x |
| life | 0.767 | 1.269 | 0.704 | **0.704** | 1.09x |
| loop | 0.064 | 0.300 | 0.077 | **0.056** | 1.13x |
| lz | 0.392 | 0.609 | 0.398 | **0.349** | 1.12x |
| mandel | 0.209 | 0.392 | **0.177** | 0.179 | 1.17x |
| matmul | 0.361 | 1.145 | 0.324 | **0.321** | 1.12x |
| nbody | 0.683 | 1.545 | 0.622 | **0.568** | 1.20x |
| nqueens | 0.885 | 1.361 | **0.636** | 0.716 | 1.24x |
| qsort | 0.380 | 0.600 | 0.390 | **0.372** | 1.02x |
| raytrace | 0.362 | 0.941 | 0.378 | **0.243** | 1.49x |
| sha256 | 0.536 | 1.031 | **0.315** | 0.328 | 1.63x |
| sieve | 0.338 | 0.767 | **0.289** | 0.310 | 1.09x |
| strings | **0.092** | 0.134 | 0.130 | 0.139 | 0.66x |
| tak | 0.268 | 0.942 | 0.460 | **0.263** | 1.02x |
| vec | 0.022 | 0.126 | **0.016** | 0.017 | 1.28x |
| vm | 0.568 | 0.661 | 0.471 | **0.464** | 1.22x |
| wordfreq | 0.292 | 0.370 | 0.265 | **0.261** | 1.12x |

```mermaid
xychart-beta
    title "cpc time relative to gcc -O2 (1.0 = equal, lower is better)"
    x-axis ["binary_trees", "dijkstra", "expr", "fib", "hashmap", "kmeans", "life", "loop", "lz", "mandel", "matmul", "nbody", "nqueens", "qsort", "raytrace", "sha256", "sieve", "strings", "tak", "vec", "vm", "wordfreq"]
    y-axis "ratio"
    bar [0.59, 1.08, 1.19, 1.10, 1.20, 1.66, 1.09, 1.13, 1.12, 1.17, 1.12, 1.20, 1.24, 1.02, 1.49, 1.63, 1.09, 0.66, 1.02, 1.28, 1.22, 1.12]
```

## Peak memory (max rss)

| benchmark | cpc | gcc -O0 | gcc -O1 | gcc -O2 | cpc / gcc -O2 |
|---|---:|---:|---:|---:|---:|
| binary_trees | 15.9 MiB | 33.3 MiB | 33.3 MiB | 33.3 MiB | 0.48x |
| dijkstra | 45.0 MiB | 46.2 MiB | 46.4 MiB | 46.5 MiB | 0.97x |
| expr | 6.6 MiB | 6.6 MiB | 6.6 MiB | 6.6 MiB | 1.00x |
| fib | 6.6 MiB | 6.6 MiB | 6.6 MiB | 6.6 MiB | 1.00x |
| hashmap | 97.5 MiB | 97.0 MiB | 97.1 MiB | 97.0 MiB | 1.00x |
| kmeans | 11.4 MiB | 12.6 MiB | 12.7 MiB | 12.7 MiB | 0.89x |
| life | 6.6 MiB | 6.6 MiB | 6.6 MiB | 6.6 MiB | 1.00x |
| loop | 6.6 MiB | 6.6 MiB | 6.6 MiB | 6.6 MiB | 1.00x |
| lz | 64.8 MiB | 66.3 MiB | 66.3 MiB | 66.3 MiB | 0.98x |
| mandel | 6.6 MiB | 6.6 MiB | 6.6 MiB | 6.6 MiB | 1.00x |
| matmul | 14.8 MiB | 16.3 MiB | 16.2 MiB | 16.3 MiB | 0.91x |
| nbody | 6.6 MiB | 6.6 MiB | 6.6 MiB | 6.6 MiB | 1.00x |
| nqueens | 6.6 MiB | 6.6 MiB | 6.6 MiB | 6.6 MiB | 1.00x |
| qsort | 38.1 MiB | 39.4 MiB | 39.5 MiB | 39.4 MiB | 0.97x |
| raytrace | 6.6 MiB | 6.6 MiB | 6.6 MiB | 6.6 MiB | 1.00x |
| sha256 | 63.9 MiB | 65.2 MiB | 65.3 MiB | 65.3 MiB | 0.98x |
| sieve | 19.1 MiB | 20.3 MiB | 20.3 MiB | 20.4 MiB | 0.93x |
| strings | 6.6 MiB | 6.6 MiB | 6.6 MiB | 6.6 MiB | 1.00x |
| tak | 6.6 MiB | 6.6 MiB | 6.6 MiB | 6.6 MiB | 1.00x |
| vec | 6.6 MiB | 6.6 MiB | 6.6 MiB | 6.6 MiB | 1.00x |
| vm | 6.6 MiB | 6.6 MiB | 6.6 MiB | 6.6 MiB | 1.00x |
| wordfreq | 32.4 MiB | 83.9 MiB | 84.3 MiB | 84.2 MiB | 0.38x |

## Build time and binary size

| benchmark | cpc build | gcc -O0 build | gcc -O1 build | gcc -O2 build | cpc size | gcc -O0 size | gcc -O1 size | gcc -O2 size |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| binary_trees | 0.016s | 0.288s | 0.367s | 0.256s | 30 KiB | 16 KiB | 16 KiB | 16 KiB |
| dijkstra | 0.013s | 0.249s | 0.376s | 0.258s | 25 KiB | 17 KiB | 17 KiB | 16 KiB |
| expr | 0.014s | 0.291s | 0.380s | 0.398s | 34 KiB | 17 KiB | 17 KiB | 17 KiB |
| fib | 0.019s | 0.281s | 0.403s | 0.407s | 24 KiB | 16 KiB | 16 KiB | 16 KiB |
| hashmap | 0.013s | 0.266s | 0.353s | 0.406s | 25 KiB | 17 KiB | 17 KiB | 16 KiB |
| kmeans | 0.013s | 0.296s | 0.428s | 0.412s | 29 KiB | 16 KiB | 16 KiB | 16 KiB |
| life | 0.013s | 0.506s | 0.351s | 0.444s | 24 KiB | 16 KiB | 16 KiB | 16 KiB |
| loop | 0.011s | 0.359s | 0.336s | 0.287s | 24 KiB | 16 KiB | 16 KiB | 16 KiB |
| lz | 0.014s | 0.337s | 0.400s | 0.395s | 29 KiB | 17 KiB | 17 KiB | 16 KiB |
| mandel | 0.011s | 0.231s | 0.373s | 0.359s | 24 KiB | 16 KiB | 16 KiB | 16 KiB |
| matmul | 0.012s | 0.412s | 0.299s | 0.370s | 24 KiB | 16 KiB | 16 KiB | 16 KiB |
| nbody | 0.014s | 0.291s | 0.352s | 0.366s | 24 KiB | 16 KiB | 16 KiB | 16 KiB |
| nqueens | 0.013s | 0.366s | 0.290s | 0.370s | 24 KiB | 17 KiB | 17 KiB | 17 KiB |
| qsort | 0.014s | 0.345s | 0.375s | 0.312s | 24 KiB | 16 KiB | 16 KiB | 16 KiB |
| raytrace | 0.017s | 0.264s | 0.376s | 0.419s | 34 KiB | 21 KiB | 17 KiB | 17 KiB |
| sha256 | 0.014s | 0.343s | 0.388s | 0.368s | 29 KiB | 17 KiB | 17 KiB | 17 KiB |
| sieve | 0.011s | 0.332s | 0.471s | 0.413s | 24 KiB | 16 KiB | 16 KiB | 16 KiB |
| strings | 0.014s | 0.347s | 0.355s | 0.298s | 25 KiB | 16 KiB | 16 KiB | 16 KiB |
| tak | 0.022s | 0.383s | 0.306s | 0.318s | 25 KiB | 16 KiB | 16 KiB | 16 KiB |
| vec | 0.012s | 0.418s | 0.336s | 0.236s | 25 KiB | 16 KiB | 16 KiB | 16 KiB |
| vm | 0.013s | 0.331s | 0.375s | 0.467s | 24 KiB | 16 KiB | 16 KiB | 16 KiB |
| wordfreq | 0.019s | 0.336s | 0.347s | 0.274s | 35 KiB | 17 KiB | 17 KiB | 17 KiB |

## Detail

| benchmark | what it stresses | binary | best | median | cpu (user+sys) |
|---|---|---|---:|---:|---:|
| binary_trees | allocation heavy: millions of small heap nodes built, walked and freed recursively | cpc | 0.553 | 0.585 | 0.553 |
|  |  | gcc -O0 | 1.064 | 1.097 | 1.068 |
|  |  | gcc -O1 | 0.961 | 1.004 | 0.963 |
|  |  | gcc -O2 | 0.939 | 0.958 | 0.944 |
| dijkstra | graph search: shortest paths on a 400k node random graph (csr arrays + a binary heap) | cpc | 0.919 | 0.924 | 0.924 |
|  |  | gcc -O0 | 1.408 | 1.419 | 1.402 |
|  |  | gcc -O1 | 0.824 | 0.849 | 0.824 |
|  |  | gcc -O2 | 0.853 | 0.865 | 0.856 |
| expr | a tiny language front end: generate 3000 expression strings, tokenize + parse them into heap | cpc | 0.933 | 0.943 | 0.937 |
|  |  | gcc -O0 | 1.174 | 1.186 | 1.180 |
|  |  | gcc -O1 | 1.032 | 1.049 | 1.026 |
|  |  | gcc -O2 | 0.782 | 0.785 | 0.776 |
| fib | call overhead: naive recursion | cpc | 0.091 | 0.093 | 0.090 |
|  |  | gcc -O0 | 0.158 | 0.165 | 0.157 |
|  |  | gcc -O1 | 0.159 | 0.163 | 0.158 |
|  |  | gcc -O2 | 0.083 | 0.088 | 0.083 |
| hashmap | a hand written open addressing hash table (int -> int) that grows: memory traffic + data dependent branches | cpc | 0.392 | 0.403 | 0.391 |
|  |  | gcc -O0 | 0.519 | 0.527 | 0.517 |
|  |  | gcc -O1 | 0.377 | 0.387 | 0.378 |
|  |  | gcc -O2 | 0.326 | 0.349 | 0.327 |
| kmeans | clustering: k-means (k = 24) over 300k 4-d points stored as an array of structs, 25 iterations | cpc | 0.347 | 0.357 | 0.348 |
|  |  | gcc -O0 | 0.816 | 0.831 | 0.820 |
|  |  | gcc -O1 | 0.292 | 0.305 | 0.293 |
|  |  | gcc -O2 | 0.209 | 0.219 | 0.210 |
| life | cellular automaton: conway's game of life on a 1024x1024 torus, 250 generations, two swapped buffers | cpc | 0.767 | 0.777 | 0.771 |
|  |  | gcc -O0 | 1.269 | 1.303 | 1.258 |
|  |  | gcc -O1 | 0.704 | 0.719 | 0.703 |
|  |  | gcc -O2 | 0.704 | 0.713 | 0.706 |
| loop | tight loop over a local array: indexing, loads/stores, compound assignment | cpc | 0.064 | 0.064 | 0.063 |
|  |  | gcc -O0 | 0.300 | 0.311 | 0.301 |
|  |  | gcc -O1 | 0.077 | 0.082 | 0.077 |
|  |  | gcc -O2 | 0.056 | 0.057 | 0.056 |
| lz | compression: an lz77 style compressor (hash table match finder) and decompressor over 24 MiB of text | cpc | 0.392 | 0.398 | 0.393 |
|  |  | gcc -O0 | 0.609 | 0.633 | 0.612 |
|  |  | gcc -O1 | 0.398 | 0.401 | 0.400 |
|  |  | gcc -O2 | 0.349 | 0.353 | 0.351 |
| mandel | float arithmetic in a hot loop | cpc | 0.209 | 0.210 | 0.210 |
|  |  | gcc -O0 | 0.392 | 0.402 | 0.394 |
|  |  | gcc -O1 | 0.177 | 0.179 | 0.173 |
|  |  | gcc -O2 | 0.179 | 0.181 | 0.176 |
| matmul | dense linear algebra: 600x600 matrix multiply (cache friendly i-k-j) plus a transpose | cpc | 0.361 | 0.370 | 0.356 |
|  |  | gcc -O0 | 1.145 | 1.162 | 1.136 |
|  |  | gcc -O1 | 0.324 | 0.336 | 0.324 |
|  |  | gcc -O2 | 0.321 | 0.343 | 0.322 |
| nbody | float compute over an array of structs: the classic 5 body simulation | cpc | 0.683 | 0.686 | 0.685 |
|  |  | gcc -O0 | 1.545 | 1.567 | 1.553 |
|  |  | gcc -O1 | 0.622 | 0.643 | 0.626 |
|  |  | gcc -O2 | 0.568 | 0.576 | 0.561 |
| nqueens | backtracking search: count every n-queens solution for n = 13 with bitmasks, plus a sudoku solver | cpc | 0.885 | 0.896 | 0.879 |
|  |  | gcc -O0 | 1.361 | 1.410 | 1.363 |
|  |  | gcc -O1 | 0.636 | 0.655 | 0.638 |
|  |  | gcc -O2 | 0.716 | 0.729 | 0.718 |
| qsort | pointers, indexing, recursion, data dependent branches | cpc | 0.380 | 0.390 | 0.381 |
|  |  | gcc -O0 | 0.600 | 0.605 | 0.603 |
|  |  | gcc -O1 | 0.390 | 0.396 | 0.392 |
|  |  | gcc -O2 | 0.372 | 0.381 | 0.373 |
| raytrace | a small ray tracer: structs by value, operator overloading, recursion, sqrt | cpc | 0.362 | 0.363 | 0.354 |
|  |  | gcc -O0 | 0.941 | 0.963 | 0.931 |
|  |  | gcc -O1 | 0.378 | 0.383 | 0.376 |
|  |  | gcc -O2 | 0.243 | 0.249 | 0.241 |
| sha256 | bit twiddling: sha-256 over 64 MiB of generated data, then 200k chained hashes of the digest | cpc | 0.536 | 0.544 | 0.536 |
|  |  | gcc -O0 | 1.031 | 1.048 | 1.033 |
|  |  | gcc -O1 | 0.315 | 0.326 | 0.316 |
|  |  | gcc -O2 | 0.328 | 0.334 | 0.330 |
| sieve | byte array traffic: sieve of eratosthenes | cpc | 0.338 | 0.356 | 0.339 |
|  |  | gcc -O0 | 0.767 | 0.900 | 0.771 |
|  |  | gcc -O1 | 0.289 | 0.299 | 0.291 |
|  |  | gcc -O2 | 0.310 | 0.320 | 0.312 |
| strings | allocation heavy: building short strings, freed automatically as they go (memory efficiency) | cpc | 0.092 | 0.094 | 0.090 |
|  |  | gcc -O0 | 0.134 | 0.143 | 0.132 |
|  |  | gcc -O1 | 0.130 | 0.134 | 0.128 |
|  |  | gcc -O2 | 0.139 | 0.141 | 0.137 |
| tak | function call heavy: takeuchi + ackermann, deep non-tail recursion | cpc | 0.268 | 0.270 | 0.265 |
|  |  | gcc -O0 | 0.942 | 0.976 | 0.940 |
|  |  | gcc -O1 | 0.460 | 0.462 | 0.460 |
|  |  | gcc -O2 | 0.263 | 0.281 | 0.263 |
| vec | structs by value, operator overloading, struct returns | cpc | 0.022 | 0.022 | 0.022 |
|  |  | gcc -O0 | 0.126 | 0.129 | 0.126 |
|  |  | gcc -O1 | 0.016 | 0.016 | 0.016 |
|  |  | gcc -O2 | 0.017 | 0.017 | 0.017 |
| vm | an interpreter: a stack machine running bytecode through a switch jump table | cpc | 0.568 | 0.584 | 0.570 |
|  |  | gcc -O0 | 0.661 | 0.689 | 0.664 |
|  |  | gcc -O1 | 0.471 | 0.482 | 0.473 |
|  |  | gcc -O2 | 0.464 | 0.487 | 0.466 |
| wordfreq | text processing with the library: generate 3M words, count them in a ds.hashmap, rank with ds.vector.sort | cpc | 0.292 | 0.295 | 0.293 |
|  |  | gcc -O0 | 0.370 | 0.403 | 0.372 |
|  |  | gcc -O1 | 0.265 | 0.276 | 0.261 |
|  |  | gcc -O2 | 0.261 | 0.267 | 0.257 |

## Outputs (last line, identical for every binary)

| benchmark | output |
|---|---|
| binary_trees | `long lived 18 524287` |
| dijkstra | `1995325 461821798` |
| expr | `4440268 1108114 82197935` |
| fib | `39088169` |
| hashmap | `1900200 4194304 2786547 31553750` |
| kmeans | `207 86080766589` |
| life | `71333 121056607` |
| loop | `550000000` |
| lz | `25165824 17209103 3 319723642` |
| mandel | `82259361` |
| matmul | `-1411053 -3072` |
| nbody | `-169056787` |
| nqueens | `73712 4235799657` |
| qsort | `0 67 1073345289 2147482746` |
| raytrace | `1115031503 710007825` |
| sha256 | `ba365893a784a6007b8373518e6310b870786b9a13e5a5e163ef420947325947` |
| sieve | `1270607` |
| strings | `42518516` |
| tak | `68 162300` |
| vec | `262500 20000` |
| vm | `201170 380000009` |
| wordfreq | `78735 aa:758 bh:694 co:667 511288948` |
