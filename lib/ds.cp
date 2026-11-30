// ============================================================================
//  ds.cp - data structures and algorithms
//
//      import "ds"
//
//  ds.vector<T> (growable array), ds.map<K, V> (hash map), ds.list<T>
//  (doubly linked list), algorithms (sort, reverse, find, binary_search) and
//  the string helpers that produce vectors (split, join, free_all). each type
//  frees its memory when it goes out of scope and speaks the python style
//  protocol: for-in, len(), `x in c`, if (c), print(c) / f"{c}".
//  not part of std: a program that never imports ds doesn't carry it.
// ============================================================================

// ---- vector<T>: a growable array ----------------------------------------------------
//     let v = ds.vector<int>{}    v.push(3)    v[0] = 4    v.count    v.pop()
//     for (let& x in v) x *= 2         `3 in v`     len(v)     if (v)     print(v)
// it frees its buffer when it goes out of scope (it has _on_destroy, so a copy
// out of a local moves it). elements are copied in and out as plain bytes:
// they are not destroyed with it (free strings with free_all).

template<T> struct vector { T * items; int count; int cap }

template<T> void _on_destroy(vector<T> & v) { free((char *)v.items) }

template<T> void reserve(vector<T> & v, int n)
{
    if (n <= v.cap) return
    v.items = (T *)realloc((char *)v.items, n * sizeof(T))
    memset((char *)(v.items + v.cap), 0, (n - v.cap) * sizeof(T))
    v.cap = n
}
template<T> void push(vector<T> & v, T item)
{
    if (v.count == v.cap) reserve(v, v.cap ? v.cap * 2 : 8)
    v.items[v.count] = item
    v.count++
}
template<T> T pop(vector<T> & v)
{
    if (v.count == 0) __panic("pop: the vector is empty")
    v.count--
    return v.items[v.count]
}
template<T> T * operator[](vector<T> & v, int i)
{
    if ((uint)i >= (uint)v.count) __panic(f"vector index {i} out of range (count {v.count})")
    return &v.items[i]
}
template<T> T last(vector<T> & v) => v[v.count - 1]
template<T> void clear(vector<T> & v) { v.count = 0 }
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
template<T> void sort(vector<T> & v, fn(T, T) -> bool less) { __sort(v.items, 0, v.count - 1, less) }
template<T> void sort(vector<T> & v) { __sort(v.items, 0, v.count - 1, (T a, T b) => a < b) }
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


// algorithms on a vector (sort is above)
template<T> void reverse(vector<T> & v)
{
    let i = 0, j = v.count - 1
    while (i < j) { swap(v.items[i], v.items[j]); i++; j-- }
}
template<T> int find(vector<T> & v, T x)            // first index of x, or -1
{
    for (let i = 0; i < v.count; i++) if (key_eq(v.items[i], x)) return i
    return -1
}
template<T> int binary_search(vector<T> & v, T x)   // v sorted by <: an index of x, or -1
{
    let lo = 0, hi = v.count - 1
    while (lo <= hi)
    {
        let mid = lo + (hi - lo) / 2
        if (v.items[mid] < x) lo = mid + 1
        else if (x < v.items[mid]) hi = mid - 1
        else return mid
    }
    return -1
}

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

// ---- map<K, V>: a hash map ---------------------------------------------------------
//     let m = ds.map<char *, int>{}    m.set("a", 1)    m["b"] += 2    m.get("a") (a V*,
//     null when missing)    m.has("a")    m.remove("a")    m.count
//     for (let k in m) print(k, m[k])     `k in m`    len(m)    if (m)    print(m)
// string keys are copied in (and freed with the map). other key types work when
// they have `uint __hash__(K)` and `==` (or `bool key_eq(K, K)`).

template<T> T __key_own(T k) => k
char * __key_own(char * k) => to_str(k)
template<T> void __key_drop(T k) {}
void __key_drop(char * k) { free(k) }

template<K, V> struct map { K * keys; V * vals; byte * used; int count; int cap }

template<K, V> void _on_destroy(map<K, V> & m)
{
    for (let i = 0; i < m.cap; i++) if (m.used[i]) __key_drop(m.keys[i])
    free((char *)m.keys); free((char *)m.vals); free((char *)m.used)
}
template<K, V> int __slot(map<K, V> & m, K key)   // where key is, or the free slot it goes in
{
    let mask = m.cap - 1
    let i = (int)(__hash__(key) & (uint)mask)
    while (m.used[i] && !key_eq(m.keys[i], key)) i = (i + 1) & mask
    return i
}
template<K, V> void __grow(map<K, V> & m)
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
template<K, V> void set(map<K, V> & m, K key, V val)
{
    if ((m.count + 1) * 4 > m.cap * 3) __grow(m)
    let i = __slot(m, key)
    if (!m.used[i]) { m.used[i] = 1; m.keys[i] = __key_own(key); m.count++ }
    m.vals[i] = val
}
template<K, V> V * get(map<K, V> & m, K key)
{
    if (m.count == 0) return null
    let i = __slot(m, key)
    if (m.used[i]) return &m.vals[i]
    return null
}
template<K, V> V get(map<K, V> & m, K key, V fallback)
{
    let p = get(m, key)
    if (p) return *p
    return fallback
}
template<K, V> bool has(map<K, V> & m, K key) => get(m, key) != null
template<K, V> V * operator[](map<K, V> & m, K key)   // inserts a zero value when missing
{
    if (!has(m, key)) { V zero; set(m, key, zero) }
    return &m.vals[__slot(m, key)]
}
template<K, V> bool remove(map<K, V> & m, K key)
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

// ---- list<T>: a doubly linked list ------------------------------------------------------
//     let l = ds.list<int>{}    l.push_back(1)    l.push_front(0)    l.pop_back()
//     l.front()    l.back()    l.count    for (let& x in l) ...    `3 in l`    print(l)
// O(1) at both ends. nodes are freed with the list (it has _on_destroy); elements
// are plain bytes, as in vector.

template<T> struct list_node { list_node<T> * prev; list_node<T> * next; T value }
template<T> struct list { list_node<T> * head; list_node<T> * tail; int count }

template<T> void clear(list<T> & l)
{
    let n = l.head
    while (n) { let next = n->next; free((char *)n); n = next }
    l.head = null
    l.tail = null
    l.count = 0
}
template<T> void _on_destroy(list<T> & l) { clear(l) }

template<T> void push_back(list<T> & l, T x)
{
    let n = (list_node<T> *)alloc(sizeof(list_node<T>))
    n->value = x
    n->prev = l.tail
    if (l.tail) l.tail->next = n
    else l.head = n
    l.tail = n
    l.count++
}
template<T> void push_front(list<T> & l, T x)
{
    let n = (list_node<T> *)alloc(sizeof(list_node<T>))
    n->value = x
    n->next = l.head
    if (l.head) l.head->prev = n
    else l.tail = n
    l.head = n
    l.count++
}
template<T> T __unlink(list<T> & l, list_node<T> * n)
{
    if (n->prev) n->prev->next = n->next
    else l.head = n->next
    if (n->next) n->next->prev = n->prev
    else l.tail = n->prev
    l.count--
    let x = n->value
    free((char *)n)
    return x
}
template<T> T pop_back(list<T> & l)
{
    if (!l.tail) __panic("pop_back: the list is empty")
    return __unlink(l, l.tail)
}
template<T> T pop_front(list<T> & l)
{
    if (!l.head) __panic("pop_front: the list is empty")
    return __unlink(l, l.head)
}
template<T> T * front(list<T> & l)
{
    if (!l.head) __panic("front: the list is empty")
    return &l.head->value
}
template<T> T * back(list<T> & l)
{
    if (!l.tail) __panic("back: the list is empty")
    return &l.tail->value
}
template<T> bool remove(list<T> & l, T x)            // the first x; false when absent
{
    for (let n = l.head; n; n = n->next)
        if (key_eq(n->value, x)) { __unlink(l, n); return true }
    return false
}
template<T> void reverse(list<T> & l)
{
    let n = l.head
    while (n) { let next = n->next; n->next = n->prev; n->prev = next; n = next }
    let h = l.head
    l.head = l.tail
    l.tail = h
}

// ---- special functions (manual 8.9) --------------------------------------------------

template<T> int __len__(vector<T> & v) => v.count
template<T> struct vector_iter { T * at; T * end }
template<T> vector_iter<T> __iter__(vector<T> & v) => vector_iter<T>{v.items, v.items + v.count}
template<T> T * __next__(vector_iter<T> & it)
{
    if (it.at == it.end) return null
    let p = it.at
    it.at++
    return p
}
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

template<K, V> int __len__(map<K, V> & m) => m.count
template<K, V> bool __contains__(map<K, V> & m, K key) => has(m, key)
template<K, V> struct map_iter { map<K, V> * m; int i }
template<K, V> map_iter<K, V> __iter__(map<K, V> & m) => map_iter<K, V>{&m, 0}
template<K, V> K * __next__(map_iter<K, V> & it)   // the keys, in table order
{
    while (it.i < it.m->cap)
    {
        let i = it.i
        it.i++
        if (it.m->used[i]) return &it.m->keys[i]
    }
    return null
}
template<K, V> char * __str__(map<K, V> & m)   // {"a": 1, "b": 2}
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


template<T> int __len__(list<T> & l) => l.count
template<T> struct list_iter { list_node<T> * at }
template<T> list_iter<T> __iter__(list<T> & l) => list_iter<T>{l.head}
template<T> T * __next__(list_iter<T> & it)
{
    if (!it.at) return null
    let p = &it.at->value
    it.at = it.at->next
    return p
}
template<T> bool __contains__(list<T> & l, T x)
{
    for (let n = l.head; n; n = n->next) if (key_eq(n->value, x)) return true
    return false
}
template<T> char * __str__(list<T> & l)   // [1, 2, 3]
{
    __sb_t b = {0}
    __sb_char(b, '[')
    for (let n = l.head; n; n = n->next)
    {
        if (n != l.head) __sb_add(b, ", ")
        __repr_add(b, n->value)
    }
    __sb_char(b, ']')
    return __sb_finish(b)
}
