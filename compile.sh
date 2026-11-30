#!/bin/sh
# builds the compiler (cpc). requires any c++14 compiler; nothing else.
set -e
CXX="${CXX:-$(command -v g++ > /dev/null && echo g++ || echo clang++)}"
$CXX -std=c++14 -O2 -Wall -Wno-unused-function -o cpc main.cpp
echo "built ./cpc"
echo "try:   ./cpc examples/hello.cp -o hello && ./hello"
