#!/bin/sh
# builds the compiler (cpc). requires any c++14 compiler; nothing else.
# uses $CXX if set, else the first one found: g++, clang++, c++
set -e
if [ -z "$CXX" ]; then
    for c in g++ clang++ c++; do
        if command -v "$c" > /dev/null 2>&1; then CXX="$c"; break; fi
    done
fi
[ -n "$CXX" ] || { echo "no c++ compiler found: install g++ or clang++, or set CXX"; exit 1; }
$CXX -std=c++14 -O2 -Wall -Wno-unused-function -D_CRT_SECURE_NO_WARNINGS -o cpc main.cpp
echo "built ./cpc with $CXX"
echo "try:   ./cpc examples/hello.cp -o hello && ./hello"
