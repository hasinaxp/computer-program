#pragma once

// ============================================================================
//  utils.hpp
//
//  Small foundation the whole compiler is built on:
//    - arena_t   : bump allocator. everything the compiler builds (tokens,
//                  ast nodes, types, ir) lives in one arena and is freed
//                  in one shot when the process exits.
//    - list_t<T> : tiny growable array (the only "container" we use).
//    - sb_t      : string builder.
//    - diagnostics: pretty compiler errors with source line + caret.
//    - misc      : file io, string helpers.
//
//  No dependencies outside the C standard library.
// ============================================================================

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdarg.h>
#include <math.h>

// ----------------------------------------------------------------------------
// arena allocator
// ----------------------------------------------------------------------------

struct arena_block_t
{
    arena_block_t * next;
    size_t          used;
    size_t          cap;
    char *          data;
};

struct arena_t
{
    arena_block_t * head;
    size_t          block_size;
};

static arena_t create_arena(size_t block_size = 1 << 20);
static void *  arena_alloc_raw(arena_t & arena, size_t size);
template<typename T>
static T *     allocate(arena_t & arena, int count = 1);
static void    destroy_arena(arena_t & arena);

// the compiler uses a single global arena. one-shot process, one-shot memory.
static arena_t g_arena = create_arena();

// ----------------------------------------------------------------------------
// list_t - growable array (malloc backed, grows by doubling)
// ----------------------------------------------------------------------------

template<typename T>
struct list_t
{
    T * items;
    int count;
    int cap;

    T &       operator[](int i)       { return items[i]; }
    const T & operator[](int i) const { return items[i]; }
};

template<typename T>
static void push(list_t<T> & list, T item);
template<typename T>
static T pop(list_t<T> & list);

// ----------------------------------------------------------------------------
// string builder
// ----------------------------------------------------------------------------

struct sb_t
{
    char * data;
    int    len;
    int    cap;
};

static void   sb_append(sb_t & sb, const char * s, int n = -1);
static void   sb_append_char(sb_t & sb, char c);
static void   sb_printf(sb_t & sb, const char * fmt, ...);
static char * sb_finish(sb_t & sb); // null terminated copy in arena

// ----------------------------------------------------------------------------
// strings & files
// ----------------------------------------------------------------------------

static char * str_dup(const char * s, int n = -1);            // arena copy
static bool   str_eq(const char * a, const char * b);
static char * str_format(const char * fmt, ...);              // arena printf
static char * read_entire_file(const char * path);            // null on error

// ----------------------------------------------------------------------------
// diagnostics
// ----------------------------------------------------------------------------

struct name_pair_t { const char * a; const char * b; };

struct source_file_t
{
    const char * path;
    char *       src;
    const char * module;               // its names' prefix ("geometry"), 0 for the main file and std
    list_t<name_pair_t> imports;       // import "x" [as a]: alias -> module prefix ("" = main file)
    list_t<name_pair_t> froms;         // from "x" import n: n -> qualified name
    bool         is_lib;               // in a library directory: its functions compile only when used
    source_file_t * parent;            // a `submodule name { }` block: the module around it (its names are seen too)
};

// where a token came from. every token / ast node keeps one of these so any
// stage of the compiler can produce a precise error message.
static const char * g_lib_dir = "lib"; // library includes (std.cp, thread.cp) live here

struct src_pos_t
{
    source_file_t * file;
    int             line; // 1 based
    int             col;  // 1 based
};

static void error_at(src_pos_t pos, const char * fmt, ...);   // prints + exit(1)
[[noreturn]] static void fatal(const char * fmt, ...);                   // no position

// ----------------------------------------------------------------------------
// hashing: interned strings, and maps from a string / a pointer to an int.
// these keep name lookup constant time, so compile time grows linearly with
// the size of the program.
// ----------------------------------------------------------------------------

static const char * intern(const char * s, int n);   // one shared copy per spelling

struct strmap_t // string (by content) -> int
{
    const char ** keys;
    int *         vals;
    int           cap;   // power of two, 0 while empty
    int           count;
};

static int * strmap_find(strmap_t & m, const char * key);      // 0: absent
static void  strmap_put(strmap_t & m, const char * key, int val);

struct ptrmap_t // pointer -> int
{
    const void ** keys;
    int *         vals;
    int           cap;
    int           count;
};

static int * ptrmap_find(ptrmap_t & m, const void * key);
static void  ptrmap_put(ptrmap_t & m, const void * key, int val);

// ============================================================================
// implementations
// ============================================================================

static arena_t create_arena(size_t block_size)
{
    arena_t arena = {};
    arena.block_size = block_size;
    return arena;
}

static void * arena_alloc_raw(arena_t & arena, size_t size)
{
    size = (size + 15) & ~(size_t)15; // 16 byte alignment
    arena_block_t * b = arena.head;
    if (!b || b->used + size > b->cap)
    {
        size_t cap = size > arena.block_size ? size : arena.block_size;
        b = (arena_block_t *)malloc(sizeof(arena_block_t));
        b->data = (char *)malloc(cap);
        b->cap  = cap;
        b->used = 0;
        b->next = arena.head;
        arena.head = b;
    }
    void * ptr = b->data + b->used;
    b->used += size;
    memset(ptr, 0, size);
    return ptr;
}

template<typename T>
static T * allocate(arena_t & arena, int count)
{
    return (T *)arena_alloc_raw(arena, sizeof(T) * (size_t)count);
}

static void destroy_arena(arena_t & arena)
{
    arena_block_t * b = arena.head;
    while (b)
    {
        arena_block_t * next = b->next;
        free(b->data);
        free(b);
        b = next;
    }
    arena.head = 0;
}

template<typename T>
static void push(list_t<T> & list, T item)
{
    if (list.count >= list.cap)
    {
        list.cap   = list.cap ? list.cap * 2 : 8;
        list.items = (T *)realloc(list.items, sizeof(T) * (size_t)list.cap);
    }
    list.items[list.count++] = item;
}

template<typename T>
static T pop(list_t<T> & list)
{
    return list.items[--list.count];
}

static void sb_append(sb_t & sb, const char * s, int n)
{
    if (n < 0) n = (int)strlen(s);
    if (sb.len + n + 1 > sb.cap)
    {
        sb.cap  = sb.cap ? sb.cap : 64;
        while (sb.len + n + 1 > sb.cap) sb.cap *= 2;
        sb.data = (char *)realloc(sb.data, (size_t)sb.cap);
    }
    memcpy(sb.data + sb.len, s, (size_t)n);
    sb.len += n;
    sb.data[sb.len] = 0;
}

static void sb_append_char(sb_t & sb, char c)
{
    sb_append(sb, &c, 1);
}

static void sb_printf(sb_t & sb, const char * fmt, ...)
{
    char buf[4096];
    va_list args;
    va_start(args, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    sb_append(sb, buf, n);
}

static char * sb_finish(sb_t & sb)
{
    char * out = str_dup(sb.data ? sb.data : "", sb.len);
    free(sb.data);
    sb = {};
    return out;
}

static char * str_dup(const char * s, int n)
{
    if (n < 0) n = (int)strlen(s);
    char * out = allocate<char>(g_arena, n + 1);
    memcpy(out, s, (size_t)n);
    out[n] = 0;
    return out;
}

static bool str_eq(const char * a, const char * b)
{
    return strcmp(a, b) == 0;
}

static char * str_format(const char * fmt, ...)
{
    char buf[4096];
    va_list args;
    va_start(args, fmt);
    vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    return str_dup(buf);
}

static char * read_entire_file(const char * path)
{
    FILE * f = fopen(path, "rb");
    if (!f) return 0;
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    char * data = allocate<char>(g_arena, (int)size + 1);
    size_t got = fread(data, 1, (size_t)size, f);
    fclose(f);
    data[got] = 0;
    return data;
}

static uint64_t hash_bytes(const char * s, size_t n) // fnv-1a
{
    uint64_t h = 1469598103934665603ull;
    for (size_t i = 0; i < n; i++) { h ^= (uint8_t)s[i]; h *= 1099511628211ull; }
    return h;
}

static uint64_t hash_ptr(const void * p)
{
    uint64_t h = (uint64_t)(uintptr_t)p;
    h ^= h >> 33; h *= 0xff51afd7ed558ccdull; h ^= h >> 33;
    return h;
}

struct intern_table_t { const char ** slots; int cap; int count; };
static intern_table_t g_interned;

static const char * intern(const char * s, int n)
{
    intern_table_t & t = g_interned;
    if ((t.count + 1) * 2 > t.cap)
    {
        intern_table_t old = t;
        t.cap   = old.cap ? old.cap * 2 : 4096;
        t.slots = (const char **)calloc((size_t)t.cap, sizeof(char *));
        for (int i = 0; i < old.cap; i++)
        {
            const char * k = old.slots[i];
            if (!k) continue;
            int j = (int)(hash_bytes(k, strlen(k)) & (uint64_t)(t.cap - 1));
            while (t.slots[j]) j = (j + 1) & (t.cap - 1);
            t.slots[j] = k;
        }
        free(old.slots);
    }
    for (int i = (int)(hash_bytes(s, (size_t)n) & (uint64_t)(t.cap - 1)); ; i = (i + 1) & (t.cap - 1))
    {
        const char * k = t.slots[i];
        if (!k)
        {
            t.slots[i] = str_dup(s, n);
            t.count++;
            return t.slots[i];
        }
        if (strncmp(k, s, (size_t)n) == 0 && k[n] == 0) return k;
    }
}

static int * strmap_find(strmap_t & m, const char * key)
{
    if (!m.cap) return 0;
    for (int i = (int)(hash_bytes(key, strlen(key)) & (uint64_t)(m.cap - 1)); ; i = (i + 1) & (m.cap - 1))
    {
        if (!m.keys[i]) return 0;
        if (m.keys[i] == key || str_eq(m.keys[i], key)) return &m.vals[i];
    }
}

static void strmap_put(strmap_t & m, const char * key, int val)
{
    if ((m.count + 1) * 2 > m.cap)
    {
        strmap_t old = m;
        m.cap   = old.cap ? old.cap * 2 : 64;
        m.keys  = (const char **)calloc((size_t)m.cap, sizeof(char *));
        m.vals  = (int *)calloc((size_t)m.cap, sizeof(int));
        m.count = 0;
        for (int i = 0; i < old.cap; i++) if (old.keys[i]) strmap_put(m, old.keys[i], old.vals[i]);
        free(old.keys);
        free(old.vals);
    }
    for (int i = (int)(hash_bytes(key, strlen(key)) & (uint64_t)(m.cap - 1)); ; i = (i + 1) & (m.cap - 1))
    {
        if (!m.keys[i]) { m.keys[i] = key; m.vals[i] = val; m.count++; return; }
        if (m.keys[i] == key || str_eq(m.keys[i], key)) { m.vals[i] = val; return; }
    }
}

static int * ptrmap_find(ptrmap_t & m, const void * key)
{
    if (!m.cap) return 0;
    for (int i = (int)(hash_ptr(key) & (uint64_t)(m.cap - 1)); ; i = (i + 1) & (m.cap - 1))
    {
        if (!m.keys[i]) return 0;
        if (m.keys[i] == key) return &m.vals[i];
    }
}

static void ptrmap_put(ptrmap_t & m, const void * key, int val)
{
    if ((m.count + 1) * 2 > m.cap)
    {
        ptrmap_t old = m;
        m.cap   = old.cap ? old.cap * 2 : 64;
        m.keys  = (const void **)calloc((size_t)m.cap, sizeof(void *));
        m.vals  = (int *)calloc((size_t)m.cap, sizeof(int));
        m.count = 0;
        for (int i = 0; i < old.cap; i++) if (old.keys[i]) ptrmap_put(m, old.keys[i], old.vals[i]);
        free(old.keys);
        free(old.vals);
    }
    for (int i = (int)(hash_ptr(key) & (uint64_t)(m.cap - 1)); ; i = (i + 1) & (m.cap - 1))
    {
        if (!m.keys[i]) { m.keys[i] = key; m.vals[i] = val; m.count++; return; }
        if (m.keys[i] == key) { m.vals[i] = val; return; }
    }
}

static void print_source_line(src_pos_t pos)
{
    if (!pos.file || !pos.file->src) return;
    const char * s = pos.file->src;
    int line = 1;
    while (*s && line < pos.line)
    {
        if (*s == '\n') line++;
        s++;
    }
    const char * end = s;
    while (*end && *end != '\n') end++;
    fprintf(stderr, "  %4d | %.*s\n", pos.line, (int)(end - s), s);
    fprintf(stderr, "       | ");
    for (int i = 1; i < pos.col; i++) fputc(s[i - 1] == '\t' ? '\t' : ' ', stderr);
    fprintf(stderr, "^\n");
}

static void error_at(src_pos_t pos, const char * fmt, ...)
{
    char buf[4096];
    va_list args;
    va_start(args, fmt);
    vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    fprintf(stderr, "%s:%d:%d: error: %s\n",
            pos.file ? pos.file->path : "<unknown>", pos.line, pos.col, buf);
    print_source_line(pos);
    exit(1);
}

[[noreturn]] static void fatal(const char * fmt, ...)
{
    char buf[4096];
    va_list args;
    va_start(args, fmt);
    vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    fprintf(stderr, "error: %s\n", buf);
    exit(1);
}
