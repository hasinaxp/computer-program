/* a tiny self-contained plugin for examples/dynlib.cp
 *
 *     linux:    cc -shared -fPIC -nostdlib -o examples/plugin.so examples/plugin.c
 *     windows:  clang -shared -nostdlib -Wl,-noentry -o examples/plugin.dll examples/plugin.c
 *
 * `long long`: 64 bits on both (a windows `long` is 32, and __ccall hands
 * back all of rax). a dll exports only what is marked.
 */
#ifdef _WIN32
#define EXPORT __declspec(dllexport)
#else
#define EXPORT
#endif

EXPORT long long add(long long a, long long b) { return a + b; }
EXPORT long long mul(long long a, long long b) { return a * b; }
