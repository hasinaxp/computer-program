/* a tiny self-contained plugin for examples/dynlib.cp
 *
 *     cc -shared -fPIC -nostdlib -o examples/plugin.so examples/plugin.c
 */
long add(long a, long b) { return a + b; }
long mul(long a, long b) { return a * b; }
