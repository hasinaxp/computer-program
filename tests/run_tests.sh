#!/bin/sh
# builds the compiler, compiles every example, runs it and compares the output
# (stdout + stderr) against tests/expected/<name>.txt. every example is built
# twice: optimized (the default) and with -O0, and both must match.
# tests/programs/ holds programs that pin down semantics the optimizer must
# keep (their expected output was produced by the -O0 build).
# run from the project root:  sh tests/run_tests.sh
set -e
cd "$(dirname "$0")/.."

sh scripts/compile.sh > /dev/null
mkdir -p build

# the dynlib example needs its plugin; build it if a c compiler is around
if command -v cc > /dev/null 2>&1; then
    cc -shared -fPIC -nostdlib -o examples/plugin.so examples/plugin.c
fi

pass=0
fail=0
for mode in "" "-O0"; do
for src in examples/*.cp tests/programs/*.cp; do
    name=$(basename "$src" .cp)
    [ "$name" = "dynlib" ] && [ ! -f examples/plugin.so ] && continue

    flags="$mode"
    [ "$name" = "safe" ] && flags="$flags --safe"   # demonstrates runtime checks

    ./cpc "$src" $flags -o "build/$name"
    # crash/safe exit non-zero on purpose; capture stderr for their traces
    "./build/$name" > "build/$name.txt" 2>&1 || true

    label="$name${mode:+ $mode}"
    if [ -f "tests/expected/$name.txt" ]; then
        if diff -u "tests/expected/$name.txt" "build/$name.txt" > /dev/null; then
            echo "PASS $label"
            pass=$((pass + 1))
        else
            echo "FAIL $label"
            diff -u "tests/expected/$name.txt" "build/$name.txt" || true
            fail=$((fail + 1))
        fi
    else
        echo "ran  $label (no expected output recorded)"
    fi
done
done

# tests/errors/: programs that must not compile. the first line says what the
# error must contain:  // expect: <text>
for src in tests/errors/*.cp; do
    want=$(head -1 "$src" | sed 's|^// expect: ||')
    if ./cpc "$src" -o build/err_test 2> build/err.txt; then
        echo "FAIL $src (compiled, expected: $want)"; fail=$((fail + 1))
    elif grep -qF "$want" build/err.txt; then
        echo "PASS $src"; pass=$((pass + 1))
    else
        echo "FAIL $src"; cat build/err.txt; fail=$((fail + 1))
    fi
done

echo "----"
echo "$pass passed, $fail failed"
[ "$fail" -eq 0 ]
