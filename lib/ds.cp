// ============================================================================
//  ds.cp - data structures and algorithms                     import "ds"
//
//      let v = ds.vector<int>{}; v.push(3); v.push(1); v.sort()      // [1, 3]
//      let m = ds.hashmap<char *, int>{}; m.set("a", 1); m["b"] += 2
//      for (let k in m) println(k, m.get(k, 0))                      // keys
//      let parts = ds.split("a,b,c", ","); defer ds.free_all(parts)
//      println(ds.join(parts, "-"))                                   // a-b-c
//
//  vector<T>                     a growable array
//      v.push(x) pop() last() clear() reserve(n) insert(i, x) remove_at(i)
//      v[i] v.count
//  hashmap<K, V>                 keys hashed by value (char * by its text)
//      m.set(k, v) has(k) remove(k)
//      m.get(k) -> V *           null when absent
//      m.get(k, fallback) -> V   the value, or fallback
//      m[k]                      a V&, inserting 0 when absent
//  hashset<T>
//      s.add(x) -> bool          true when x was new
//      has remove clear union_with subtract intersect_with is_subset
//  deque<T>                      a ring buffer
//      push_back push_front pop_back pop_front front() back() (T *) d[i]
//  data_view<T>                  a borrowed slice: { items, count }, frees nothing
//      view(p, n) view(v) view(str) slice(x, lo, hi)
//      == != starts_with ends_with to_vector to_str (a view<char>)
//  algorithms                    on a vector or a view
//      sort(x) sort(x, less) reverse(x) find(x, v) -> index | -1
//      binary_search(x, v) -> index | -1      (x sorted)
//  strings
//      split(s, sep) -> vector<char *>        fresh copies: free with free_all
//      split_view(s, sep) -> vector<data_view<char>>   no copies
//      join(parts, sep) -> char *             free_all(v)
//
//  NOTES
//      every container frees its memory at scope exit; returning or copying
//      it out of a local moves it. they all speak the python protocol:
//      for-in, len(x), `x in c`, if (c), println(c) / f"{c}". elements are
//      copied as plain bytes and not destroyed with the container (free
//      strings with free_all).
// ============================================================================

// ---- vector<T>: a growable array ----------------------------------------------------
//     let v = ds.vector<int>{}    v.push(3)    v[0] = 4    v.count    v.pop()
//     for (let& x in v) x *= 2         `3 in v`     len(v)     if (v)     println(v)
// it frees its buffer when it goes out of scope (it has _on_destroy, so a copy
// out of a local moves it). elements are copied in and out as plain bytes:
// they are not destroyed with it (free strings with free_all).

// a growable array: push / pop / v[i], frees its buffer at scope exit
template<T> struct vector { T * items; int count; int cap }

template<T> void _on_destroy(vector<T> & v) { free((char *)v.items) }

// make room for n items without growing again
template<T> void reserve(vector<T> & v, int n)
{
    if (n <= v.cap) return
    v.items = (T *)realloc((char *)v.items, n * sizeof(T))
    memset((char *)(v.items + v.cap), 0, (n - v.cap) * sizeof(T))
    v.cap = n
}
// add item at the end
template<T> void push(vector<T> & v, T item)
{
    if (v.count == v.cap) reserve(v, v.cap ? v.cap * 2 : 8)
    v.items[v.count] = item
    v.count++
}
// remove and return the last item
template<T> T pop(vector<T> & v)
{
    if (v.count == 0) __panic("pop: the vector is empty")
    v.count--
    return v.items[v.count]
}
// v[i]: the item at i (bounds checked)
template<T> T * operator[](vector<T> & v, int i)
{
    if ((uint)i >= (uint)v.count) __panic(f"vector index {i} out of range (count {v.count})")
    return &v.items[i]
}
template<T> T last(vector<T> & v) => v[v.count - 1]   // the last item
template<T> void clear(vector<T> & v) { v.count = 0 }   // remove every item (keeps the buffer)
// put item at index i, shifting the rest right
template<T> void insert(vector<T> & v, int i, T item)
{
    if (i < 0 || i > v.count) __panic(f"insert at {i}: out of range (count {v.count})")
    push(v, item)
    for (let k = v.count - 1; k > i; k--) v.items[k] = v.items[k - 1]
    v.items[i] = item
}
template<T> T remove_at(vector<T> & v, int i)   // keeps the order
{
    let item = v[i]
    for (let k = i; k < v.count - 1; k++) v.items[k] = v.items[k + 1]
    v.count--
    return item
}
// sort in place by less(a, b)
template<T> void sort(vector<T> & v, fn(T, T) -> bool less) { __sort(v.items, 0, v.count - 1, less) }
template<T> void sort(vector<T> & v) { __sort(v.items, 0, v.count - 1, (T a, T b) => a < b) }   // sort in place, smallest first
// sort the viewed items in place by less(a, b)
template<T> void sort(data_view<T> d, fn(T, T) -> bool less) { __sort(d.items, 0, d.count - 1, less) }
// sort the viewed items in place, smallest first
template<T> void sort(data_view<T> d) { __sort(d.items, 0, d.count - 1, (T a, T b) => a < b) }
template<T> void __sort(T * a, int lo, int hi, fn(T, T) -> bool less)   // quicksort, insertion sort below 16
{
    while (hi - lo >= 16)
    {
        let mid = lo + (hi - lo) / 2
        if (less(a[mid], a[lo])) swap(a[mid], a[lo])
        if (less(a[hi], a[lo]))  swap(a[hi], a[lo])
        if (less(a[hi], a[mid])) swap(a[hi], a[mid])
        let p = a[mid]
        let i = lo, j = hi
        while (i <= j)
        {
            while (less(a[i], p)) i++
            while (less(p, a[j])) j--
            if (i <= j) { swap(a[i], a[j]); i++; j-- }
        }
        if (j - lo < hi - i) { __sort(a, lo, j, less); lo = i }   // recurse into the smaller half
        else { __sort(a, i, hi, less); hi = j }
    }
    for (let i = lo + 1; i <= hi; i++)
    {
        let x = a[i]
        let k = i - 1
        while (k >= lo && less(x, a[k])) { a[k + 1] = a[k]; k-- }
        a[k + 1] = x
    }
}


// algorithms on a vector or a view (sort is above): the vector ones view it
template<T> void reverse(data_view<T> d)
{
    let i = 0, j = d.count - 1
    while (i < j) { swap(d.items[i], d.items[j]); i++; j-- }
}
template<T> int find(data_view<T> d, T x)            // first index of x, or -1
{
    for (let i = 0; i < d.count; i++) if (key_eq(d.items[i], x)) return i
    return -1
}
template<T> int binary_search(data_view<T> d, T x)   // d sorted by <: an index of x, or -1
{
    let lo = 0, hi = d.count - 1
    while (lo <= hi)
    {
        let mid = lo + (hi - lo) / 2
        if (d.items[mid] < x) lo = mid + 1
        else if (x < d.items[mid]) hi = mid - 1
        else return mid
    }
    return -1
}
template<T> void reverse(vector<T> & v) { reverse(view(v)) }   // reverse the order in place
template<T> int find(vector<T> & v, T x) => find(view(v), x)   // the index of the first x, -1 when absent
// the index of x in a sorted vector, -1 when absent
template<T> int binary_search(vector<T> & v, T x) => binary_search(view(v), x)

// ---- data_view<T>: a borrowed slice ---------------------------------------------------
//     let d = ds.view(v)    ds.view(ptr, n)    ds.view("text")    v.slice(1, 3)    d.slice(lo, hi)
//     d[i]    d.count    d == e    d.find(x)    d.starts_with(e)    d.ends_with(e)    d.sort()
//     for (let& x in d) ...    `x in d`    len(d)    if (d)    println(d)    d.to_vector()
// {items, count} over memory something else owns: copying it copies the pointer,
// nothing is freed with it. it is valid while its owner is alive and not resized
// (a vector that grows moves its items). writes through it change the owner.
// data_view<char> is a string view: it prints as its text, to_str(d) copies it
// out, and split_view cuts a string into views without allocating the parts.

// a non owning view of count items at items (data_view<char>: a string view)
template<T> struct data_view { T * items; int count }

template<T> data_view<T> view(T * p, int n) => data_view<T>{p, n}   // a view of n items at p
template<T> data_view<T> view(vector<T> & v) => data_view<T>{v.items, v.count}   // a view of the vector's items
data_view<char> view(const char * s) => data_view<char>{(char *)s, len(s)}   // a view of the string's characters
template<T> data_view<T> slice(data_view<T> d, int lo, int hi)   // [lo, hi)
{
    if (lo < 0 || hi < lo || hi > d.count) __panic(f"slice [{lo}, {hi}) out of range (count {d.count})")
    return data_view<T>{d.items + lo, hi - lo}
}
template<T> data_view<T> slice(vector<T> & v, int lo, int hi) => slice(view(v), lo, hi)   // a view of items lo..hi-1
// d[i]: the item at i (bounds checked)
template<T> T * operator[](data_view<T> d, int i)
{
    if ((uint)i >= (uint)d.count) __panic(f"view index {i} out of range (count {d.count})")
    return &d.items[i]
}
template<T> bool operator==(data_view<T> a, data_view<T> b)   // same elements
{
    if (a.count != b.count) return false
    for (let i = 0; i < a.count; i++) if (!key_eq(a.items[i], b.items[i])) return false
    return true
}
template<T> bool operator!=(data_view<T> a, data_view<T> b) => !(a == b)   // do the views hold different items?
// does d start with the items of p?
template<T> bool starts_with(data_view<T> d, data_view<T> p) => p.count <= d.count && slice(d, 0, p.count) == p
// does d end with the items of p?
template<T> bool ends_with(data_view<T> d, data_view<T> p) => p.count <= d.count && slice(d, d.count - p.count, d.count) == p
template<T> vector<T> to_vector(data_view<T> d)   // a copy that owns its elements
{
    vector<T> v
    reserve(v, d.count)
    for (let i = 0; i < d.count; i++) push(v, d.items[i])
    return v
}
char * to_str(data_view<char> d) => substr(d.items, 0, d.count)   // a fresh string

vector<data_view<char>> split_view(data_view<char> s, const char * sep)   // views into s
{
    vector<data_view<char>> parts
    let m = len(sep), i = 0, at = 0
    while (m > 0 && at + m <= s.count)
    {
        let k = 0
        while (k < m && s.items[at + k] == sep[k]) k++
        if (k == m) { parts.push(slice(s, i, at)); at += m; i = at }
        else at++
    }
    parts.push(slice(s, i, s.count))
    return parts
}
// split s at every sep into views into s (no copies)
vector<data_view<char>> split_view(const char * s, const char * sep) => split_view(view(s), sep)

// ---- strings <-> vectors ------------------------------------------------------------

void free_all(vector<char *> & v)   // free every string in v, then empty it
{
    for (let i = 0; i < v.count; i++) free(v.items[i])
    v.count = 0
}

vector<char *> split(const char * s, const char * sep)   // free the parts with free_all
{
    vector<char *> parts
    let m = len(sep), i = 0
    if (m > 0)
        for (;;)
        {
            let j = index_of(s, sep, i)
            if (j < 0) break
            parts.push(substr(s, i, j - i))
            i = j + m
        }
    parts.push(to_str(s + i))
    return parts
}

// the parts glued with sep between them: a fresh string
char * join(vector<char *> & parts, const char * sep)
{
    __sb_t b = {0}
    for (let i = 0; i < parts.count; i++)
    {
        if (i > 0) __sb_add(b, sep)
        __sb_add(b, parts.items[i])
    }
    return __sb_finish(b)
}

// ---- hashmap<K, V> ---------------------------------------------------------------
//     let m = ds.hashmap<char *, int>{}    m.set("a", 1)    m["b"] += 2    m.get("a") (a V*,
//     null when missing)    m.has("a")    m.remove("a")    m.count
//     for (let k in m) println(k, m[k])     `k in m`    len(m)    if (m)    println(m)
// string keys are copied in (and freed with the map). other key types work when
// they have `uint __hash__(K)` and `==` (or `bool key_eq(K, K)`).

template<T> T __key_own(T k) => k
char * __key_own(char * k) => to_str(k)
template<T> void __key_drop(T k) {}
void __key_drop(char * k) { free(k) }

// a hash map: set(m, k, v), get(m, k), m.has(k), for (let k in m); frees at scope exit
template<K, V> struct hashmap { K * keys; V * vals; byte * used; int count; int cap }

template<K, V> void _on_destroy(hashmap<K, V> & m)
{
    for (let i = 0; i < m.cap; i++) if (m.used[i]) __key_drop(m.keys[i])
    free((char *)m.keys); free((char *)m.vals); free((char *)m.used)
}
template<K, V> int __slot(hashmap<K, V> & m, K key)   // where key is, or the free slot it goes in
{
    let mask = m.cap - 1
    let i = (int)(__hash__(key) & (uint)mask)
    while (m.used[i] && !key_eq(m.keys[i], key)) i = (i + 1) & mask
    return i
}
template<K, V> void __grow(hashmap<K, V> & m)
{
    let ok = m.keys, ov = m.vals, ou = m.used, oc = m.cap
    m.cap = oc ? oc * 2 : 16
    m.keys = (K *)alloc(m.cap * sizeof(K))
    m.vals = (V *)alloc(m.cap * sizeof(V))
    m.used = (byte *)alloc(m.cap)
    for (let i = 0; i < oc; i++)
        if (ou[i])
        {
            let j = __slot(m, ok[i])
            m.used[j] = 1
            m.keys[j] = ok[i]
            m.vals[j] = ov[i]
        }
    free((char *)ok); free((char *)ov); free((char *)ou)
}
// store val under key (replacing an old value)
template<K, V> void set(hashmap<K, V> & m, K key, V val)
{
    if ((m.count + 1) * 4 > m.cap * 3) __grow(m)
    let i = __slot(m, key)
    if (!m.used[i]) { m.used[i] = 1; m.keys[i] = __key_own(key); m.count++ }
    m.vals[i] = val
}
// the value stored under key, null when absent
template<K, V> V * get(hashmap<K, V> & m, K key)
{
    if (m.count == 0) return null
    let i = __slot(m, key)
    if (m.used[i]) return &m.vals[i]
    return null
}
// the value stored under key, fallback when absent
template<K, V> V get(hashmap<K, V> & m, K key, V fallback)
{
    let p = get(m, key)
    if (p) return *p
    return fallback
}
template<K, V> bool has(hashmap<K, V> & m, K key) => get(m, key) != null   // is key in the map?
template<K, V> V * operator[](hashmap<K, V> & m, K key)   // inserts a zero value when missing
{
    if (!has(m, key)) { V zero; set(m, key, zero) }
    return &m.vals[__slot(m, key)]
}
// remove key; false when it wasn't there
template<K, V> bool remove(hashmap<K, V> & m, K key)
{
    if (m.count == 0) return false
    let mask = m.cap - 1
    let i = __slot(m, key)
    if (!m.used[i]) return false
    __key_drop(m.keys[i])
    m.used[i] = 0
    m.count--
    let j = i
    for (;;)   // shift the rest of the run back over the hole
    {
        j = (j + 1) & mask
        if (!m.used[j]) break
        let h = (int)(__hash__(m.keys[j]) & (uint)mask)
        if (j > i ? (h <= i || h > j) : (h <= i && h > j))
        {
            m.keys[i] = m.keys[j]
            m.vals[i] = m.vals[j]
            m.used[i] = 1
            m.used[j] = 0
            i = j
        }
    }
    return true
}

// ---- hashset<T>: a hash set -----------------------------------------------------------------
//     let s = ds.hashset<int>{}    s.add(3) (true when new)    s.has(3)    s.remove(3)    s.count
//     for (let x in s) ...    `3 in s`    len(s)    if (s)    println(s)
//     a.union_with(b)    a.intersect_with(b)    a.subtract(b)    a.is_subset(b)
// same rules as hashmap: string keys are copied in (and freed with the set); other
// types need `uint __hash__(T)` and `==` (or `bool key_eq(T, T)`).

// a hash set: add(s, x), s.has(x), for (let x in s); frees at scope exit
template<T> struct hashset { T * keys; byte * used; int count; int cap }

// remove every item
template<T> void clear(hashset<T> & s)
{
    for (let i = 0; i < s.cap; i++) if (s.used[i]) { __key_drop(s.keys[i]); s.used[i] = 0 }
    s.count = 0
}
template<T> void _on_destroy(hashset<T> & s) { clear(s); free((char *)s.keys); free((char *)s.used) }
template<T> int __slot(hashset<T> & s, T x)
{
    let mask = s.cap - 1
    let i = (int)(__hash__(x) & (uint)mask)
    while (s.used[i] && !key_eq(s.keys[i], x)) i = (i + 1) & mask
    return i
}
template<T> void __grow(hashset<T> & s)
{
    let ok = s.keys, ou = s.used, oc = s.cap
    s.cap = oc ? oc * 2 : 16
    s.keys = (T *)alloc(s.cap * sizeof(T))
    s.used = (byte *)alloc(s.cap)
    for (let i = 0; i < oc; i++)
        if (ou[i]) { let j = __slot(s, ok[i]); s.used[j] = 1; s.keys[j] = ok[i] }
    free((char *)ok); free((char *)ou)
}
template<T> bool add(hashset<T> & s, T x)   // true when x was not there yet
{
    if ((s.count + 1) * 4 > s.cap * 3) __grow(s)
    let i = __slot(s, x)
    if (s.used[i]) return false
    s.used[i] = 1
    s.keys[i] = __key_own(x)
    s.count++
    return true
}
template<T> bool has(hashset<T> & s, T x) => s.count > 0 && s.used[__slot(s, x)] != 0   // is x in the set?
// remove x; false when it wasn't there
template<T> bool remove(hashset<T> & s, T x)
{
    if (s.count == 0) return false
    let mask = s.cap - 1
    let i = __slot(s, x)
    if (!s.used[i]) return false
    __key_drop(s.keys[i])
    s.used[i] = 0
    s.count--
    let j = i
    for (;;)   // shift the rest of the run back over the hole
    {
        j = (j + 1) & mask
        if (!s.used[j]) break
        let h = (int)(__hash__(s.keys[j]) & (uint)mask)
        if (j > i ? (h <= i || h > j) : (h <= i && h > j))
        {
            s.keys[i] = s.keys[j]
            s.used[i] = 1
            s.used[j] = 0
            i = j
        }
    }
    return true
}
template<T> void union_with(hashset<T> & a, hashset<T> & b)   // a gets every element of b
{
    for (let i = 0; i < b.cap; i++) if (b.used[i]) add(a, b.keys[i])
}
template<T> void subtract(hashset<T> & a, hashset<T> & b)     // a loses every element of b
{
    for (let i = 0; i < b.cap; i++) if (b.used[i]) remove(a, b.keys[i])
}
template<T> void intersect_with(hashset<T> & a, hashset<T> & b)   // a keeps what b has too
{
    let i = 0
    while (i < a.cap)   // a removal can shift a later key back into slot i: look again
        if (a.used[i] && !has(b, a.keys[i])) remove(a, a.keys[i])
        else i++
}
template<T> bool is_subset(hashset<T> & a, hashset<T> & b)    // every element of a is in b
{
    for (let i = 0; i < a.cap; i++) if (a.used[i] && !has(b, a.keys[i])) return false
    return true
}

// ---- deque<T>: a double-ended queue ------------------------------------------------------
//     let d = ds.deque<int>{}    d.push_back(1)    d.push_front(0)    d.pop_back()
//     d.pop_front()    d.front()    d.back()    d[i]    d.count    for (let& x in d) ...
// a ring buffer: O(1) at both ends and by index, one block (it has _on_destroy);
// elements are plain bytes, as in vector.

template<T> struct deque { T * items; int head; int count; int cap }   // cap: a power of 2

template<T> void _on_destroy(deque<T> & d) { free((char *)d.items) }
template<T> void clear(deque<T> & d) { d.head = 0; d.count = 0 }   // remove every item
template<T> void __grow(deque<T> & d)   // double, unwrapping the ring to the front
{
    let nc = d.cap ? d.cap * 2 : 8
    let items = (T *)alloc(nc * sizeof(T))
    for (let i = 0; i < d.count; i++) items[i] = d.items[(d.head + i) & (d.cap - 1)]
    free((char *)d.items)
    d.items = items
    d.head = 0
    d.cap = nc
}
// add x at the back
template<T> void push_back(deque<T> & d, T x)
{
    if (d.count == d.cap) __grow(d)
    d.items[(d.head + d.count) & (d.cap - 1)] = x
    d.count++
}
// add x at the front
template<T> void push_front(deque<T> & d, T x)
{
    if (d.count == d.cap) __grow(d)
    d.head = (d.head - 1) & (d.cap - 1)
    d.items[d.head] = x
    d.count++
}
// remove and return the back item
template<T> T pop_back(deque<T> & d)
{
    if (d.count == 0) __panic("pop_back: the deque is empty")
    d.count--
    return d.items[(d.head + d.count) & (d.cap - 1)]
}
// remove and return the front item
template<T> T pop_front(deque<T> & d)
{
    if (d.count == 0) __panic("pop_front: the deque is empty")
    let x = d.items[d.head]
    d.head = (d.head + 1) & (d.cap - 1)
    d.count--
    return x
}
// d[i]: the i-th item from the front (bounds checked)
template<T> T * operator[](deque<T> & d, int i)
{
    if ((uint)i >= (uint)d.count) __panic(f"deque index {i} out of range (count {d.count})")
    return &d.items[(d.head + i) & (d.cap - 1)]
}
// the front item
template<T> T * front(deque<T> & d)
{
    if (d.count == 0) __panic("front: the deque is empty")
    return &d.items[d.head]
}
// the back item
template<T> T * back(deque<T> & d)
{
    if (d.count == 0) __panic("back: the deque is empty")
    return &d.items[(d.head + d.count - 1) & (d.cap - 1)]
}

// ---- special functions (manual 8.9) --------------------------------------------------

template<T> int __len__(vector<T> & v) => v.count   // len(v): the item count
template<T> struct vector_iter { T * at; T * end }   // for-in over a vector or view: a pointer walking the items
template<T> vector_iter<T> __iter__(vector<T> & v) => vector_iter<T>{v.items, v.items + v.count}   // for (let x in v)
// the next item, null at the end
template<T> T * __next__(vector_iter<T> & it)
{
    if (it.at == it.end) return null
    let p = it.at
    it.at++
    return p
}
// x in v: a linear search
template<T> bool __contains__(vector<T> & v, T x)
{
    for (let i = 0; i < v.count; i++) if (key_eq(v.items[i], x)) return true
    return false
}
template<T> char * __str__(vector<T> & v)   // [1, 2, 3]
{
    __sb_t b = {0}
    __sb_char(b, '[')
    for (let i = 0; i < v.count; i++)
    {
        if (i > 0) __sb_add(b, ", ")
        __repr_add(b, v.items[i])
    }
    __sb_char(b, ']')
    return __sb_finish(b)
}

template<T> int __len__(data_view<T> d) => d.count   // len(d): the item count
template<T> vector_iter<T> __iter__(data_view<T> d) => vector_iter<T>{d.items, d.items + d.count}   // for (let x in d)
template<T> bool __contains__(data_view<T> d, T x) => find(d, x) >= 0   // x in d: a linear search
template<T> char * __str__(data_view<T> d)   // [1, 2, 3]
{
    __sb_t b = {0}
    __sb_char(b, '[')
    for (let i = 0; i < d.count; i++)
    {
        if (i > 0) __sb_add(b, ", ")
        __repr_add(b, d.items[i])
    }
    __sb_char(b, ']')
    return __sb_finish(b)
}
bool __contains__(data_view<char> d, int c) => find(d, (char)c) >= 0   // 'a' in d
char * __str__(data_view<char> d) => substr(d.items, 0, d.count)   // a string view prints as its text
void __repr_add(__sb_t & b, data_view<char> d)   // inside a container: quoted
{
    __sb_char(b, '"')
    for (let i = 0; i < d.count; i++) __sb_char(b, d.items[i])
    __sb_char(b, '"')
}

template<K, V> int __len__(hashmap<K, V> & m) => m.count   // len(m): the number of keys
template<K, V> bool __contains__(hashmap<K, V> & m, K key) => has(m, key)   // key in m
template<K, V> struct hashmap_iter { hashmap<K, V> * m; int i }   // for-in over a hashmap: its keys
template<K, V> hashmap_iter<K, V> __iter__(hashmap<K, V> & m) => hashmap_iter<K, V>{&m, 0}   // for (let k in m): every key
template<K, V> K * __next__(hashmap_iter<K, V> & it)   // the keys, in table order
{
    while (it.i < it.m->cap)
    {
        let i = it.i
        it.i++
        if (it.m->used[i]) return &it.m->keys[i]
    }
    return null
}
template<K, V> char * __str__(hashmap<K, V> & m)   // {"a": 1, "b": 2}
{
    __sb_t b = {0}
    __sb_char(b, '{')
    let first = true
    for (let i = 0; i < m.cap; i++)
        if (m.used[i])
        {
            if (!first) __sb_add(b, ", ")
            first = false
            __repr_add(b, m.keys[i])
            __sb_add(b, ": ")
            __repr_add(b, m.vals[i])
        }
    __sb_char(b, '}')
    return __sb_finish(b)
}


template<T> int __len__(hashset<T> & s) => s.count   // len(s): the item count
template<T> bool __contains__(hashset<T> & s, T x) => has(s, x)   // x in s
template<T> struct hashset_iter { hashset<T> * s; int i }   // for-in over a set: its items
template<T> hashset_iter<T> __iter__(hashset<T> & s) => hashset_iter<T>{&s, 0}   // for (let x in s)
template<T> T * __next__(hashset_iter<T> & it)   // table order
{
    while (it.i < it.s->cap)
    {
        let i = it.i
        it.i++
        if (it.s->used[i]) return &it.s->keys[i]
    }
    return null
}
template<T> char * __str__(hashset<T> & s)   // {1, 2, 3}
{
    __sb_t b = {0}
    __sb_char(b, '{')
    let first = true
    for (let i = 0; i < s.cap; i++)
        if (s.used[i])
        {
            if (!first) __sb_add(b, ", ")
            first = false
            __repr_add(b, s.keys[i])
        }
    __sb_char(b, '}')
    return __sb_finish(b)
}

template<T> int __len__(deque<T> & d) => d.count   // len(d): the item count
template<T> struct deque_iter { deque<T> * d; int i }   // for-in over a deque: front to back
template<T> deque_iter<T> __iter__(deque<T> & d) => deque_iter<T>{&d, 0}   // for (let x in d)
// the next item, null at the end
template<T> T * __next__(deque_iter<T> & it)
{
    if (it.i == it.d->count) return null
    let p = &it.d->items[(it.d->head + it.i) & (it.d->cap - 1)]
    it.i++
    return p
}
// x in d: a linear search
template<T> bool __contains__(deque<T> & d, T x)
{
    for (let i = 0; i < d.count; i++) if (key_eq(d.items[(d.head + i) & (d.cap - 1)], x)) return true
    return false
}
template<T> char * __str__(deque<T> & d)   // [1, 2, 3]
{
    __sb_t b = {0}
    __sb_char(b, '[')
    for (let i = 0; i < d.count; i++)
    {
        if (i > 0) __sb_add(b, ", ")
        __repr_add(b, d.items[(d.head + i) & (d.cap - 1)])
    }
    __sb_char(b, ']')
    return __sb_finish(b)
}
