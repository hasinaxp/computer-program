#!/bin/sh
# the windows counterpart of run_tests.sh (which stays the linux runner). run
# from the project root in git bash:  sh tests/run_tests_windows.sh
# builds the compiler, compiles every example and test program, runs it and
# compares the output (stdout + stderr) byte for byte against
# tests/expected/<name>.txt - or tests/windows/expected/ for the windows only
# programs in tests/windows/. every program is built optimized and with -O0.
set -e
cd "$(dirname "$0")/.."

cmd.exe //c "scripts\\compile.bat" > /dev/null
mkdir -p build

# the C sides of the C interop tests, built if a C compiler is around (only
# for these tests: cpc itself never needs one). the .cp files are shared with
# linux: "./c_abi.so" means c_abi.dll on windows, "c_static.a" an archive of
# COFF objects
if command -v clang > /dev/null 2>&1; then
    clang -shared -o examples/plugin.dll examples/plugin.c > /dev/null
    # c_abi.c marks nothing for export (it is linux's too): export every function and variable
    clang -c -O2 -o build/c_abi.o tests/programs/c_abi.c
    exports=$(llvm-nm --extern-only --defined-only build/c_abi.o | awk '$2 ~ /^[TDB]$/ { printf " -Wl,/EXPORT:%s", $3 }')
    clang -shared -o tests/programs/c_abi.dll build/c_abi.o $exports > /dev/null
    cp tests/programs/c_abi.dll build/   # where the loader looks: next to the executable
    clang -c -O2 -DPART1 -o build/c_static1.o tests/programs/c_static.c
    clang -c -O2 -DPART2 -o build/c_static2.o tests/programs/c_static.c
    rm -f tests/programs/c_static.a
    llvm-ar rcs tests/programs/c_static.a build/c_static1.o build/c_static2.o
    # MSVC-built code: cl and lib.exe when they are on PATH (a developer
    # prompt), else clang-cl and llvm-lib (the same object and archive format)
    cc=clang-cl; ar=llvm-lib
    if command -v cl > /dev/null 2>&1; then cc=cl; ar=lib; fi
    rm -f tests/windows/c_link_msvc_archive.lib
    MSYS_NO_PATHCONV=1 $cc /nologo /c /O2 /DPART1 /Fobuild/c_link_part_one.obj tests/windows/c_link.c > /dev/null 2>&1
    MSYS_NO_PATHCONV=1 $cc /nologo /c /O2 /DPART2 /Fobuild/c_link_part_two.obj tests/windows/c_link.c > /dev/null 2>&1
    MSYS_NO_PATHCONV=1 $ar /nologo /out:tests/windows/c_link_msvc_archive.lib build/c_link_part_one.obj build/c_link_part_two.obj
fi

pass=0
fail=0
for mode in "" "-O0"; do
for src in examples/*.cp tests/programs/*.cp tests/windows/*.cp; do
    name=$(basename "$src" .cp)
    [ "$name" = "dynlib" ] && [ ! -f examples/plugin.dll ] && continue
    [ "$name" = "c_abi" ] && [ ! -f tests/programs/c_abi.dll ] && continue
    [ "$name" = "c_static" ] && [ ! -f tests/programs/c_static.a ] && continue
    [ "$name" = "c_link" ] && [ ! -f tests/windows/c_link_msvc_archive.lib ] && continue
    [ "$name" = "files_api" ] && continue   # symlinks / unix permissions: linux only
    [ "$name" = "sys_extras" ] && continue  # sh, fifos, symlinks: linux only
    expected="tests/expected/$name.txt"
    case "$src" in tests/windows/*) expected="tests/windows/expected/$name.txt" ;; esac

    flags="$mode"
    [ "$name" = "safe" ] && flags="$flags --safe"   # demonstrates runtime checks

    label="$name${mode:+ $mode}"
    if ! ./cpc.exe "$src" $flags -o "build/$name.exe" 2> build/cerr.txt; then
        echo "FAIL $label (doesn't compile)"; cat build/cerr.txt; fail=$((fail + 1)); continue
    fi
    # crash/safe exit non-zero on purpose; capture stderr for their traces
    timeout 20 "./build/$name.exe" > "build/$name.txt" 2>&1 || true

    if [ -f "$expected" ]; then
        if diff -u "$expected" "build/$name.txt" > /dev/null; then
            echo "PASS $label"
            pass=$((pass + 1))
        else
            echo "FAIL $label"
            diff -u "$expected" "build/$name.txt" || true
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
    if ./cpc.exe "$src" -o build/err_test.exe 2> build/err.txt; then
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
