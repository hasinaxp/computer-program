#!/bin/sh
# builds the compiler, compiles every example, runs it and compares the output
# (stdout + stderr) against tests/expected/<name>.txt.
# run from the project root:  sh tests/run_tests.sh
set -e
cd "$(dirname "$0")/.."

sh compile.sh > /dev/null
mkdir -p build

# the dynlib example needs its plugin; build it if a c compiler is around
if command -v cc > /dev/null 2>&1; then
    cc -shared -fPIC -nostdlib -o examples/plugin.so examples/plugin.c
fi

pass=0
fail=0
for src in examples/*.cp; do
    name=$(basename "$src" .cp)
    [ "$name" = "dynlib" ] && [ ! -f examples/plugin.so ] && continue

    flags=""
    [ "$name" = "safe" ] && flags="--safe"   # demonstrates runtime checks

    ./cpc "$src" $flags -o "build/$name"
    # crash/safe exit non-zero on purpose; capture stderr for their traces
    "./build/$name" > "build/$name.txt" 2>&1 || true

    if [ -f "tests/expected/$name.txt" ]; then
        if diff -u "tests/expected/$name.txt" "build/$name.txt" > /dev/null; then
            echo "PASS $name"
            pass=$((pass + 1))
        else
            echo "FAIL $name"
            diff -u "tests/expected/$name.txt" "build/$name.txt" || true
            fail=$((fail + 1))
        fi
    else
        echo "ran  $name (no expected output recorded)"
    fi
done

echo "----"
echo "$pass passed, $fail failed"
[ "$fail" -eq 0 ]
